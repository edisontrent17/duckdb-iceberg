# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Build

Requires [vcpkg](https://vcpkg.io/en/getting-started.html) installed separately.

```shell
# Full build
VCPKG_TOOLCHAIN_PATH='<path_to_vcpkg>/scripts/buildsystems/vcpkg.cmake' make

# Build outputs
./build/release/duckdb                                    # DuckDB binary with extension pre-loaded
./build/release/extension/iceberg/iceberg.duckdb_extension  # Loadable extension
```

## Testing

```shell
# Run all tests
make test

# Generate test data (required before running most tests)
make data   # requires python3, pyspark==3.5.0, duckdb-python

# Generate Nessie test data (requires setting env vars from scripts/nessie_env.sh first)
source scripts/nessie_env.sh
make data_nessie

# Run S3 tests (requires minio + make data first)
scripts/upload_iceberg_to_s3_test_server.sh
```

Tests are `.test` files under `test/sql/` using DuckDB's sqllogic test format. Local tests are in `test/sql/local/`, cloud tests (Glue, S3 Tables, Snowflake, R2) in `test/sql/cloud/`.

To run a single test file, use the DuckDB test runner directly:
```shell
./build/release/unittest test/sql/local/iceberg_scans/iceberg_scan.test
```

Core extensions required at test time: `httpfs`, `parquet`, `tpch`.

## Architecture

### Extension Entry Points
- `src/iceberg_extension.cpp` — `LoadInternal()` registers all functions, secret types, and storage extensions. Two storage extensions are registered: `iceberg` (→ `IcebergCatalog`) and `salesforce` (→ `SalesforceCatalog`).
- `src/iceberg_functions.cpp` — Aggregates all table/scalar functions registered with the extension.

### Catalog Layer (`src/storage/catalog/`)
`IcebergCatalog` implements DuckDB's `Catalog` interface. It holds an `IcebergAuthorization` (OAuth2, SigV4, or None), `IcebergAttachOptions`, and a `catalog_type` (`REST` or `DYNAMODB`). Schema and table listing flow through `IcebergSchemaSet` → `IcebergTableSet`.

At most call sites that need to talk to a catalog backend, there is a dispatch on `catalog_type`:
```cpp
catalog_type == IcebergCatalogType::DYNAMODB
    ? DynamoDBAPI::X(...)
    : IRCAPI::X(...)
```

### Catalog Backend APIs
- `src/catalog_api.cpp` (`IRCAPI`) — REST catalog client (Iceberg REST Catalog spec). All HTTP calls go through `IcebergAuthorization::Request()`.
- `src/dynamodb_api.cpp` (`DynamoDBAPI`) — DynamoDB catalog backend (Salesforce DataCloud / Polaris). Uses SigV4 signing. Supports both read and INSERT.

**DynamoDB catalog schema** (table: `lakehouse-catalog-table`):
- `identifier` (PK, string) — e.g. `namespace.tablename`
- `namespace` (SK, string)
- `v` (string) — UUID version for optimistic locking; updated on every commit
- `updated_at` (number) — epoch millis; updated on every commit
- `p.metadata_location` (string) — S3 URL of current metadata JSON
- `p.previous_metadata_location` (string) — S3 URL of previous metadata JSON
- `p.table_location` (string) — S3 base table location
- `p.table_type` (string) — e.g. `"ICEBERG"`
- `p.current_schema_id` (string) — current schema ID

**Commit flow** (`DynamoDBAPI::CommitTableUpdate`):
1. Read old metadata JSON from S3 (`p.metadata_location`)
2. Apply snapshot updates via yyjson in-place mutation
3. Write new metadata JSON to S3 as `<metadata-dir>/<version+1>-<uuid>.metadata.json`
4. `UpdateItem` with condition `p.metadata_location = :old_loc`, sets `p.metadata_location`, `p.previous_metadata_location`, `v` (new UUID), `updated_at`

### Authorization (`src/storage/authorization/`)
- `oauth2.cpp` — OAuth2 client credentials flow with automatic token refresh.
- `sigv4.cpp` — AWS SigV4 request signing; service name auto-detected from hostname (`dynamodb` vs `s3`).
- `none.cpp` — Unauthenticated requests.

The `IcebergAuthorization` base class provides a `Request()` virtual method used uniformly across all HTTP calls.

### Metadata Parsing (`src/metadata/`, `src/rest_catalog/objects/`)
`IcebergTableMetadata` is the central struct holding a parsed Iceberg table's snapshots, schemas, partition specs, and sort orders. It is constructed either from a REST `LoadTableResult` (`FromLoadTableResult`) or directly from a local metadata JSON file (`Parse`).

`src/rest_catalog/objects/` contains auto-generated C++ classes for all Iceberg REST API request/response objects (one file per object type). Do not hand-edit these.

### Scan Path (`src/iceberg_functions/`)
- `iceberg_scan.cpp` — Main `iceberg_scan` table function. Uses DuckDB's `MultiFileReader` infrastructure via `IcebergMultiFileList` + `IcebergMultiFileReader`.
- `iceberg_multi_file_list.cpp` — Enumerates data files from Iceberg manifest lists/manifests for a given snapshot.
- `iceberg_avro_multi_file_reader.cpp` — Reads Avro manifest and manifest-list files.
- `iceberg_deletes_file_reader.cpp` — Loads delete files (positional, equality, deletion vectors) and applies them during scan.

### Delete Handling (`src/deletes/`)
Three delete strategies: positional deletes (row position bitmaps), equality deletes (filter by column values), and deletion vectors (Roaring bitmaps). All are resolved during scan via `IcebergDeleteData`.

### Salesforce Catalog (`src/salesforce_extension.cpp`, `src/storage/catalog/salesforce_*.cpp`)
Read-only catalog that speaks Salesforce REST API. Registered as `TYPE salesforce` in `ATTACH`. Returns each row as a single `record VARCHAR` JSON column.

## Key Conventions

- `APIResult<T>` — wrapper returned by catalog API calls; check `.has_error` before accessing `.result_`. Error details are in `.error_._error.type`.
- `TableIdentifier` namespace field is accessed as `_namespace.value` (not `namespace_val`).
- `IRCEndpointBuilder` is used for all URL construction; do not concatenate URL strings manually.
- The `IcebergAttachOptions::dynamodb_table_name` field (default `"iceberg"`) is the DynamoDB table used as the catalog store. For Salesforce DataCloud the actual table name is `lakehouse-catalog-table`.
- Metadata caching is opt-in via `MAX_TABLE_STALENESS` attach option; cache logic lives in `IcebergCatalog::StoreLoadTableResult` / `TryGetValidCachedLoadTableResult`.
- `vcpkg_ports/` contains a custom `avro-cpp` port override — do not replace it with the upstream vcpkg port.

## DataCloud / Strict Java Iceberg Reader Compatibility

These issues were discovered when DataCloud's Java Iceberg reader rejected files written by DuckDB. All are fixed on the `local` branch:

### Manifest entries — bogus directory path
`PhysicalCopyToFile` emits a placeholder row with `file_path = <table_location>/data` and `record_count = 0`. Fixed in two places:
- **Scan** (`iceberg_multi_file_list.cpp` `GetDataFile`): skip entries where path doesn't end with `.parquet`/`.avro`/`.orc`
- **Write** (`iceberg_insert.cpp` `AddWrittenFiles`): skip entries with `record_count == 0` or non-`.parquet` path

### Manifest `partition_spec_id` hardcoded to 0
`iceberg_transaction_data.cpp` `CreateManifestFile` — use `table_metadata.default_spec_id` instead of hardcoded `0`.

### Manifest-list Avro fields nullable instead of required
`iceberg_manifest_list.cpp` `WriteToFile` — all required fields use the `__duckdb_nullable: false` struct in `field_ids` (same pattern as manifest file writer). Only `partitions` stays nullable. Without this, DataCloud reports: `column 'content' doesn't have expected type "int" but type ["null","int"]`.

### Parquet columns: OPTIONAL instead of REQUIRED
DataCloud validates that Iceberg `required: true` columns are REQUIRED in parquet. Added `required_columns` copy option to the parquet writer:
- `iceberg_insert.cpp` `GetBindInput` — builds list of column names where `IcebergColumnDefinition::required == true`
- `duckdb/extension/parquet/parquet_extension.cpp` — parses `required_columns` option, stores in bind data, passes to `ParquetWriter`
- `duckdb/extension/parquet/parquet_writer.cpp` — passes `can_have_nulls = false` for required columns in `CreateWriterRecursive`
- `duckdb/extension/parquet/writer/primitive_column_writer.cpp` `WriteLevels` — return early when `max_value == 0` (REQUIRED columns have no definition levels in parquet; RLE encoder crashes on 0-bit width)

### Manifest-list nullable fields: `sequence_number`, `min_sequence_number`, `added_snapshot_id`
These three fields must stay **nullable** (`["null","long"]`) in the manifest-list Avro schema — the Java Iceberg library writes them as nullable for v1/v2 backward compatibility. Making them required breaks binary format for sequence numbers ≥ 2 (zigzag `04` is interpreted as union index 2, which is out-of-bounds for a 2-element union).
- `iceberg_manifest_list.cpp` — these three fields use simple `Value::INTEGER(ID)` (nullable), not `required_field(ID)`.

### RLE encoder writes padded 256-value bit-packed blocks — DataCloud/Hyper strict validation fails
**Root cause**: `WriteCurrentBlockBP` in `duckdb/extension/parquet/include/parquet_rle_bp_encoder.hpp` always writes `BP_BLOCK_SIZE / 8 = 32 groups = 256 values` regardless of actual count. For a page with `num_values=102` that has 98 values in a BP block: 4 (RLE) + 256 (padded) = 260 encoded levels > 102. DataCloud/Hyper validates `total_encoded_levels ≤ num_values`.

**Symptom**: `Error while decoding data page (v1)... While decoding, the page contained more values than expected.`

**Why it's subtle**: For sequence_number=1 (encoded `02`), the Java union decoder misreads it as union index 1 ("long"), accidentally succeeding. For sequence_number=2 (encoded `04`), it reads union index 2 → out-of-bounds crash, which also triggered the deeper RLE block size issue for larger datasets.

**Fix** (`parquet_rle_bp_encoder.hpp`): `FinishWrite` now calls `FlushBPBlockAsRLE` for partial BP blocks, which writes remaining values as exact-count grouped RLE runs with no padding. Total encoded levels = exact actual count.

**Note**: PyArrow and DuckDB itself read the padded file fine — this is a DataCloud/Hyper-specific strictness check. The Slack tracking issue W-17289090 is a different root cause (CSV upload `_overwrite_file.parquet`); this is a DuckDB writer issue.
