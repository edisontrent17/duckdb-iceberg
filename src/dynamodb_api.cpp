#include "dynamodb_api.hpp"
#include "catalog_utils.hpp"
#include "iceberg_utils.hpp"
#include "iceberg_logging.hpp"
#include "storage/catalog/iceberg_catalog.hpp"
#include "storage/catalog/iceberg_schema_entry.hpp"
#include "rest_catalog/objects/table_metadata.hpp"
#include "yyjson.hpp"
#include "duckdb/common/file_system.hpp"
#include "duckdb/common/http_util.hpp"
#include "duckdb/common/exception/http_exception.hpp"
#include "duckdb/common/types/uuid.hpp"

using namespace duckdb_yyjson;

namespace duckdb {

// ─── Helpers ────────────────────────────────────────────────────────────────

string DynamoDBAPI::GetStringAttribute(yyjson_val *item, const char *attr_name) {
	auto *attr = yyjson_obj_get(item, attr_name);
	if (!attr) {
		return "";
	}
	auto *s_val = yyjson_obj_get(attr, "S");
	if (!s_val) {
		return "";
	}
	auto *str = yyjson_get_str(s_val);
	return str ? string(str) : "";
}

string DynamoDBAPI::BuildTableIdentifier(const vector<string> &namespace_items, const string &table_name) {
	auto ns = StringUtil::Join(namespace_items, ".");
	return ns + "." + table_name;
}

// ─── Core DynamoDB HTTP call ────────────────────────────────────────────────

unique_ptr<HTTPResponse> DynamoDBAPI::ExecuteDynamoDBRequest(ClientContext &context, IcebergCatalog &catalog,
                                                             const string &operation, const string &json_body) {
	auto endpoint_builder = IRCEndpointBuilder();
	endpoint_builder.SetHost(catalog.uri);
	// DynamoDB POST targets root "/", add a dummy path segment so the URL contains a path
	endpoint_builder.path_components.push_back("");

	HTTPHeaders headers(*context.db);
	headers.Insert("Content-Type", "application/x-amz-json-1.0");
	headers.Insert("X-Amz-Target", StringUtil::Format("DynamoDB_20120810.%s", operation));

	auto response =
	    catalog.auth_handler->Request(RequestType::POST_REQUEST, context, endpoint_builder, headers, json_body);
	if (!response->Success()) {
		throw HTTPException(*response, "DynamoDB %s request failed (HTTP %d): %s", operation, int(response->status),
		                    response->body);
	}
	return response;
}

// ─── Read metadata JSON from S3 ────────────────────────────────────────────

rest_api_objects::LoadTableResult DynamoDBAPI::ReadMetadataFromS3(ClientContext &context,
                                                                  const string &metadata_location) {
	DUCKDB_LOG(context, IcebergLogType, "DynamoDB ReadMetadataFromS3: reading '%s'", metadata_location);
	auto &fs = FileSystem::GetFileSystem(context);
	auto metadata_json = IcebergUtils::FileToString(metadata_location, fs);

	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> doc(ICUtils::api_result_to_doc(metadata_json));
	auto *root = yyjson_doc_get_root(doc.get());

	rest_api_objects::LoadTableResult result;
	result.metadata = rest_api_objects::TableMetadata::FromJSON(root);
	result.metadata_location = metadata_location;
	result.has_metadata_location = true;

	DUCKDB_LOG(context, IcebergLogType, "DynamoDB ReadMetadataFromS3: location='%s', has_snapshot_id=%s, snapshot_id=%lld, num_snapshots=%llu",
	           result.metadata.location, result.metadata.has_current_snapshot_id ? "true" : "false",
	           (long long)result.metadata.current_snapshot_id, (unsigned long long)result.metadata.snapshots.size());
	for (auto &snap : result.metadata.snapshots) {
		DUCKDB_LOG(context, IcebergLogType, "DynamoDB ReadMetadataFromS3: snapshot id=%lld, manifest_list='%s'",
		           (long long)snap.snapshot_id, snap.manifest_list);
	}
	return result;
}

// ─── GetSchemas: Scan DynamoDB and collect unique namespace values ───────────

vector<IRCAPISchema> DynamoDBAPI::GetSchemas(ClientContext &context, IcebergCatalog &catalog,
                                             const vector<string> &parent) {
	case_insensitive_set_t seen_namespaces;
	vector<IRCAPISchema> result;
	const auto &dynamodb_table = catalog.attach_options.dynamodb_table_name;
	string exclusive_start_key;

	do {
		std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> doc_p(yyjson_mut_doc_new(nullptr));
		auto *doc = doc_p.get();
		auto *root = yyjson_mut_obj(doc);
		yyjson_mut_doc_set_root(doc, root);

		yyjson_mut_obj_add_str(doc, root, "TableName", dynamodb_table.c_str());

		// Only fetch the namespace attribute to minimize data transfer
		auto *attr_names = yyjson_mut_obj(doc);
		yyjson_mut_obj_add_str(doc, attr_names, "#ns", "namespace");
		yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeNames", attr_names);
		yyjson_mut_obj_add_str(doc, root, "ProjectionExpression", "#ns");

		// Pagination
		if (!exclusive_start_key.empty()) {
			std::unique_ptr<yyjson_doc, YyjsonDocDeleter> key_doc(
			    yyjson_read(exclusive_start_key.c_str(), exclusive_start_key.size(), 0));
			if (key_doc) {
				auto *key_root = yyjson_doc_get_root(key_doc.get());
				yyjson_mut_obj_add_val(doc, root, "ExclusiveStartKey", yyjson_val_mut_copy(doc, key_root));
			}
		}

		auto json_body = ICUtils::JsonToString(std::move(doc_p));
		auto response = ExecuteDynamoDBRequest(context, catalog, "Scan", json_body);

		// Parse response and deduplicate namespaces
		std::unique_ptr<yyjson_doc, YyjsonDocDeleter> resp_doc(ICUtils::api_result_to_doc(response->body));
		auto *resp_root = yyjson_doc_get_root(resp_doc.get());
		auto *items = yyjson_obj_get(resp_root, "Items");

		if (items && yyjson_is_arr(items)) {
			yyjson_val *item;
			size_t idx, max;
			yyjson_arr_foreach(items, idx, max, item) {
				auto ns = GetStringAttribute(item, "namespace");
				if (ns.empty() || seen_namespaces.count(ns)) {
					continue;
				}
				seen_namespaces.insert(ns);
				IRCAPISchema schema;
				schema.catalog_name = catalog.GetName();
				schema.items = IRCAPI::ParseSchemaName(ns);
				result.push_back(std::move(schema));
			}
		}

		// Check for pagination
		auto *last_key = yyjson_obj_get(resp_root, "LastEvaluatedKey");
		if (last_key) {
			auto *key_str = yyjson_val_write(last_key, 0, nullptr);
			if (key_str) {
				exclusive_start_key = string(key_str);
				free(key_str);
			} else {
				exclusive_start_key.clear();
			}
		} else {
			exclusive_start_key.clear();
		}
	} while (!exclusive_start_key.empty());

	return result;
}

// ─── VerifySchemaExistence: Query GSI namespace-identifier ───────────────────

bool DynamoDBAPI::VerifySchemaExistence(ClientContext &context, IcebergCatalog &catalog, const string &schema) {
	const auto &dynamodb_table = catalog.attach_options.dynamodb_table_name;

	std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> doc_p(yyjson_mut_doc_new(nullptr));
	auto *doc = doc_p.get();
	auto *root = yyjson_mut_obj(doc);
	yyjson_mut_doc_set_root(doc, root);

	yyjson_mut_obj_add_str(doc, root, "TableName", dynamodb_table.c_str());
	yyjson_mut_obj_add_str(doc, root, "IndexName", "namespace-identifier");
	yyjson_mut_obj_add_str(doc, root, "KeyConditionExpression", "#ns = :ns");
	yyjson_mut_obj_add_int(doc, root, "Limit", 1);
	yyjson_mut_obj_add_str(doc, root, "Select", "COUNT");

	auto *attr_names = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, attr_names, "#ns", "namespace");
	yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeNames", attr_names);

	auto *attr_values = yyjson_mut_obj(doc);
	auto *ns_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, ns_val, "S", schema.c_str());
	yyjson_mut_obj_add_val(doc, attr_values, ":ns", ns_val);
	yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeValues", attr_values);

	auto json_body = ICUtils::JsonToString(std::move(doc_p));
	auto response = ExecuteDynamoDBRequest(context, catalog, "Query", json_body);

	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> resp_doc(ICUtils::api_result_to_doc(response->body));
	auto *resp_root = yyjson_doc_get_root(resp_doc.get());
	auto *count = yyjson_obj_get(resp_root, "Count");

	return count && yyjson_get_int(count) > 0;
}

// ─── GetTables: Query GSI namespace-identifier for a given namespace ─────────

vector<rest_api_objects::TableIdentifier> DynamoDBAPI::GetTables(ClientContext &context, IcebergCatalog &catalog,
                                                                  const IcebergSchemaEntry &schema) {
	vector<rest_api_objects::TableIdentifier> result;
	const auto &dynamodb_table = catalog.attach_options.dynamodb_table_name;
	auto ns_name = StringUtil::Join(schema.namespace_items, ".");
	string exclusive_start_key;

	do {
		std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> doc_p(yyjson_mut_doc_new(nullptr));
		auto *doc = doc_p.get();
		auto *root = yyjson_mut_obj(doc);
		yyjson_mut_doc_set_root(doc, root);

		yyjson_mut_obj_add_str(doc, root, "TableName", dynamodb_table.c_str());
		yyjson_mut_obj_add_str(doc, root, "IndexName", "namespace-identifier");
		yyjson_mut_obj_add_str(doc, root, "KeyConditionExpression", "#ns = :ns");

		// Filter: must have p.metadata_location (skip views/incomplete entries)
		yyjson_mut_obj_add_str(doc, root, "FilterExpression", "attribute_exists(#pml)");

		auto *attr_names = yyjson_mut_obj(doc);
		yyjson_mut_obj_add_str(doc, attr_names, "#ns", "namespace");
		yyjson_mut_obj_add_str(doc, attr_names, "#pml", "p.metadata_location");
		yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeNames", attr_names);

		auto *attr_values = yyjson_mut_obj(doc);
		auto *ns_val = yyjson_mut_obj(doc);
		yyjson_mut_obj_add_str(doc, ns_val, "S", ns_name.c_str());
		yyjson_mut_obj_add_val(doc, attr_values, ":ns", ns_val);
		yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeValues", attr_values);

		yyjson_mut_obj_add_str(doc, root, "ProjectionExpression", "identifier, #ns");

		// Pagination
		if (!exclusive_start_key.empty()) {
			std::unique_ptr<yyjson_doc, YyjsonDocDeleter> key_doc(
			    yyjson_read(exclusive_start_key.c_str(), exclusive_start_key.size(), 0));
			if (key_doc) {
				auto *key_root = yyjson_doc_get_root(key_doc.get());
				yyjson_mut_obj_add_val(doc, root, "ExclusiveStartKey", yyjson_val_mut_copy(doc, key_root));
			}
		}

		auto json_body = ICUtils::JsonToString(std::move(doc_p));
		auto response = ExecuteDynamoDBRequest(context, catalog, "Query", json_body);

		std::unique_ptr<yyjson_doc, YyjsonDocDeleter> resp_doc(ICUtils::api_result_to_doc(response->body));
		auto *resp_root = yyjson_doc_get_root(resp_doc.get());
		auto *items = yyjson_obj_get(resp_root, "Items");

		if (items && yyjson_is_arr(items)) {
			yyjson_val *item;
			size_t idx, max;
			yyjson_arr_foreach(items, idx, max, item) {
				auto identifier = GetStringAttribute(item, "identifier");
				if (identifier.empty()) {
					continue;
				}
				// Extract table name: identifier is "namespace.tablename"
				auto prefix = ns_name + ".";
				string table_name;
				if (StringUtil::StartsWith(identifier, prefix)) {
					table_name = identifier.substr(prefix.size());
				} else {
					table_name = identifier;
				}
				rest_api_objects::TableIdentifier table_id;
				table_id.name = table_name;
				table_id._namespace.value = schema.namespace_items;
				result.push_back(std::move(table_id));
			}
		}

		auto *last_key = yyjson_obj_get(resp_root, "LastEvaluatedKey");
		if (last_key) {
			auto *key_str = yyjson_val_write(last_key, 0, nullptr);
			if (key_str) {
				exclusive_start_key = string(key_str);
				free(key_str);
			} else {
				exclusive_start_key.clear();
			}
		} else {
			exclusive_start_key.clear();
		}
	} while (!exclusive_start_key.empty());

	return result;
}

// ─── GetTable: GetItem, extract metadata_location, read from S3 ────────────

APIResult<unique_ptr<const rest_api_objects::LoadTableResult>>
DynamoDBAPI::GetTable(ClientContext &context, IcebergCatalog &catalog, const IcebergSchemaEntry &schema,
                      const string &table_name) {
	auto ret = APIResult<unique_ptr<const rest_api_objects::LoadTableResult>>();
	const auto &dynamodb_table = catalog.attach_options.dynamodb_table_name;
	auto ns_name = StringUtil::Join(schema.namespace_items, ".");
	auto identifier = BuildTableIdentifier(schema.namespace_items, table_name);

	// Build GetItem request
	std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> doc_p(yyjson_mut_doc_new(nullptr));
	auto *doc = doc_p.get();
	auto *root = yyjson_mut_obj(doc);
	yyjson_mut_doc_set_root(doc, root);

	yyjson_mut_obj_add_str(doc, root, "TableName", dynamodb_table.c_str());

	auto *key = yyjson_mut_obj(doc);
	auto *id_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, id_val, "S", identifier.c_str());
	yyjson_mut_obj_add_val(doc, key, "identifier", id_val);

	auto *ns_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, ns_val, "S", ns_name.c_str());
	yyjson_mut_obj_add_val(doc, key, "namespace", ns_val);

	yyjson_mut_obj_add_val(doc, root, "Key", key);

	auto json_body = ICUtils::JsonToString(std::move(doc_p));
	auto response = ExecuteDynamoDBRequest(context, catalog, "GetItem", json_body);

	// Parse response
	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> resp_doc(ICUtils::api_result_to_doc(response->body));
	auto *resp_root = yyjson_doc_get_root(resp_doc.get());
	auto *item = yyjson_obj_get(resp_root, "Item");

	if (!item) {
		ret.has_error = true;
		ret.status_ = HTTPStatusCode::NotFound_404;
		ret.error_._error.type = "NoSuchIcebergTableException";
		ret.error_._error.message = StringUtil::Format("Table '%s.%s' not found in DynamoDB catalog", ns_name, table_name);
		return ret;
	}

	// Extract metadata location
	auto metadata_location = GetStringAttribute(item, "p.metadata_location");
	if (metadata_location.empty()) {
		ret.has_error = true;
		ret.status_ = HTTPStatusCode::InternalServerError_500;
		ret.error_._error.type = "MissingMetadataLocation";
		ret.error_._error.message =
		    StringUtil::Format("Table '%s.%s' has no 'p.metadata_location' attribute", ns_name, table_name);
		return ret;
	}

	// Read and parse the metadata JSON from S3
	auto load_result = ReadMetadataFromS3(context, metadata_location);

	ret.has_error = false;
	ret.result_ = make_uniq<const rest_api_objects::LoadTableResult>(std::move(load_result));
	return ret;
}

// ─── Apply updates to metadata JSON ─────────────────────────────────────────

static void ApplyAddSnapshot(yyjson_mut_doc *doc, yyjson_mut_val *root,
                             const rest_api_objects::TableUpdate &update) {
	auto &snapshot = update.add_snapshot_update.snapshot;
	// Log the snapshot details for debugging
	// (no context available here, so we rely on the caller's logging)

	// Add to "snapshots" array
	auto *snapshots_arr = yyjson_mut_obj_get(root, "snapshots");
	if (!snapshots_arr || !yyjson_mut_is_arr(snapshots_arr)) {
		snapshots_arr = yyjson_mut_obj_add_arr(doc, root, "snapshots");
	}

	auto *snap_obj = yyjson_mut_arr_add_obj(doc, snapshots_arr);
	yyjson_mut_obj_add_int(doc, snap_obj, "snapshot-id", snapshot.snapshot_id);
	if (snapshot.has_parent_snapshot_id) {
		yyjson_mut_obj_add_int(doc, snap_obj, "parent-snapshot-id", snapshot.parent_snapshot_id);
	}
	yyjson_mut_obj_add_int(doc, snap_obj, "sequence-number", snapshot.sequence_number);
	yyjson_mut_obj_add_int(doc, snap_obj, "timestamp-ms", snapshot.timestamp_ms);
	yyjson_mut_obj_add_strcpy(doc, snap_obj, "manifest-list", snapshot.manifest_list.c_str());

	auto *summary_obj = yyjson_mut_obj_add_obj(doc, snap_obj, "summary");
	yyjson_mut_obj_add_strcpy(doc, summary_obj, "operation", snapshot.summary.operation.c_str());
	for (auto &prop : snapshot.summary.additional_properties) {
		yyjson_mut_obj_add_strcpy(doc, summary_obj, prop.first.c_str(), prop.second.c_str());
	}
	yyjson_mut_obj_add_int(doc, snap_obj, "schema-id", snapshot.schema_id);
	if (snapshot.has_first_row_id) {
		yyjson_mut_obj_add_uint(doc, snap_obj, "first-row-id", snapshot.first_row_id);
	}
	if (snapshot.has_added_rows) {
		yyjson_mut_obj_add_uint(doc, snap_obj, "added-rows", snapshot.added_rows);
	}

	// Update last-sequence-number
	yyjson_mut_obj_remove_key(root, "last-sequence-number");
	yyjson_mut_obj_add_int(doc, root, "last-sequence-number", snapshot.sequence_number);

	// Update last-updated-ms
	yyjson_mut_obj_remove_key(root, "last-updated-ms");
	yyjson_mut_obj_add_int(doc, root, "last-updated-ms", snapshot.timestamp_ms);

	// Add to snapshot-log
	auto *snap_log = yyjson_mut_obj_get(root, "snapshot-log");
	if (!snap_log || !yyjson_mut_is_arr(snap_log)) {
		snap_log = yyjson_mut_obj_add_arr(doc, root, "snapshot-log");
	}
	auto *log_entry = yyjson_mut_arr_add_obj(doc, snap_log);
	yyjson_mut_obj_add_int(doc, log_entry, "timestamp-ms", snapshot.timestamp_ms);
	yyjson_mut_obj_add_int(doc, log_entry, "snapshot-id", snapshot.snapshot_id);
}

static void ApplySetSnapshotRef(yyjson_mut_doc *doc, yyjson_mut_val *root,
                                const rest_api_objects::TableUpdate &update) {
	auto &ref_update = update.set_snapshot_ref_update;
	auto snapshot_id = ref_update.snapshot_reference.snapshot_id;

	// Update current-snapshot-id
	yyjson_mut_obj_remove_key(root, "current-snapshot-id");
	yyjson_mut_obj_add_int(doc, root, "current-snapshot-id", snapshot_id);

	// Update refs
	auto *refs = yyjson_mut_obj_get(root, "refs");
	if (!refs || !yyjson_mut_is_obj(refs)) {
		refs = yyjson_mut_obj_add_obj(doc, root, "refs");
	}
	// Remove old ref if exists
	yyjson_mut_obj_remove_key(refs, ref_update.ref_name.c_str());
	auto *ref_obj = yyjson_mut_obj_add_obj(doc, refs, ref_update.ref_name.c_str());
	yyjson_mut_obj_add_int(doc, ref_obj, "snapshot-id", snapshot_id);
	yyjson_mut_obj_add_strcpy(doc, ref_obj, "type", ref_update.snapshot_reference.type.c_str());
}

static void ApplyUpdatesToMetadata(yyjson_mut_doc *doc, yyjson_mut_val *root,
                                   const rest_api_objects::CommitTableRequest &table_change) {
	for (auto &update : table_change.updates) {
		if (update.has_add_snapshot_update) {
			ApplyAddSnapshot(doc, root, update);
		} else if (update.has_set_snapshot_ref_update) {
			ApplySetSnapshotRef(doc, root, update);
		}
		// Other update types (add-schema, set-properties, etc.) can be added as needed
	}
}

// ─── Update metadata_location in DynamoDB with conditional check ────────────

static void UpdateMetadataLocation(ClientContext &context, IcebergCatalog &catalog,
                                   const vector<string> &namespace_items, const string &table_name,
                                   const string &old_metadata_location, const string &new_metadata_location) {
	auto identifier = DynamoDBAPI::BuildTableIdentifier(namespace_items, table_name);
	auto ns_name = StringUtil::Join(namespace_items, ".");
	const auto &dynamodb_table = catalog.attach_options.dynamodb_table_name;

	std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> doc_p(yyjson_mut_doc_new(nullptr));
	auto *doc = doc_p.get();
	auto *root = yyjson_mut_obj(doc);
	yyjson_mut_doc_set_root(doc, root);

	yyjson_mut_obj_add_str(doc, root, "TableName", dynamodb_table.c_str());

	// Key
	auto *key = yyjson_mut_obj(doc);
	auto *id_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, id_val, "S", identifier.c_str());
	yyjson_mut_obj_add_val(doc, key, "identifier", id_val);
	auto *ns_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, ns_val, "S", ns_name.c_str());
	yyjson_mut_obj_add_val(doc, key, "namespace", ns_val);
	yyjson_mut_obj_add_val(doc, root, "Key", key);

	// UpdateExpression: set new metadata location, shift current to previous, rotate version string, update timestamp
	yyjson_mut_obj_add_str(doc, root, "UpdateExpression",
	                       "SET #pml = :new_loc, #ppml = :old_loc, #v = :new_v, #uat = :now");

	// ConditionExpression: optimistic concurrency — old metadata_location must match
	yyjson_mut_obj_add_str(doc, root, "ConditionExpression", "#pml = :old_loc");

	// ExpressionAttributeNames
	auto *attr_names = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, attr_names, "#pml", "p.metadata_location");
	yyjson_mut_obj_add_str(doc, attr_names, "#ppml", "p.previous_metadata_location");
	yyjson_mut_obj_add_str(doc, attr_names, "#v", "v");
	yyjson_mut_obj_add_str(doc, attr_names, "#uat", "updated_at");
	yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeNames", attr_names);

	// Generate a new version string (UUID) for optimistic locking
	auto new_version = UUID::ToString(UUID::GenerateRandomUUID());
	auto now_ms = Timestamp::GetEpochMs(Timestamp::GetCurrentTimestamp());

	// ExpressionAttributeValues
	auto *attr_values = yyjson_mut_obj(doc);
	auto *new_loc = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, new_loc, "S", new_metadata_location.c_str());
	yyjson_mut_obj_add_val(doc, attr_values, ":new_loc", new_loc);
	auto *old_loc = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_str(doc, old_loc, "S", old_metadata_location.c_str());
	yyjson_mut_obj_add_val(doc, attr_values, ":old_loc", old_loc);
	auto *new_v = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_strcpy(doc, new_v, "S", new_version.c_str());
	yyjson_mut_obj_add_val(doc, attr_values, ":new_v", new_v);
	auto *now_val = yyjson_mut_obj(doc);
	yyjson_mut_obj_add_strcpy(doc, now_val, "N", std::to_string(now_ms).c_str());
	yyjson_mut_obj_add_val(doc, attr_values, ":now", now_val);
	yyjson_mut_obj_add_val(doc, root, "ExpressionAttributeValues", attr_values);

	auto json_body = ICUtils::JsonToString(std::move(doc_p));
	DynamoDBAPI::ExecuteDynamoDBRequest(context, catalog, "UpdateItem", json_body);
}

// ─── CommitTableUpdate: main DynamoDB commit entry point ────────────────────

void DynamoDBAPI::CommitTableUpdate(ClientContext &context, IcebergCatalog &catalog,
                                    const vector<string> &namespace_items, const string &table_name,
                                    const string &old_metadata_location,
                                    const rest_api_objects::CommitTableRequest &table_change) {
	auto &fs = FileSystem::GetFileSystem(context);

	DUCKDB_LOG(context, IcebergLogType, "DynamoDB CommitTableUpdate: table='%s', old_metadata='%s'", table_name,
	           old_metadata_location);

	// 1. Read the current metadata JSON from S3
	auto metadata_json = IcebergUtils::FileToString(old_metadata_location, fs);

	// 2. Parse as mutable yyjson doc
	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> immut_doc(
	    yyjson_read(metadata_json.c_str(), metadata_json.size(), 0));
	if (!immut_doc) {
		throw IOException("Failed to parse metadata JSON from '%s'", old_metadata_location);
	}
	std::unique_ptr<yyjson_mut_doc, YyjsonDocDeleter> mut_doc(yyjson_doc_mut_copy(immut_doc.get(), nullptr));
	auto *mut_root = yyjson_mut_doc_get_root(mut_doc.get());

	// 3. Apply the updates to the metadata JSON
	for (auto &update : table_change.updates) {
		if (update.has_add_snapshot_update) {
			auto &snap = update.add_snapshot_update.snapshot;
			DUCKDB_LOG(context, IcebergLogType,
			           "DynamoDB CommitTableUpdate: add-snapshot id=%lld, manifest-list='%s'",
			           (long long)snap.snapshot_id, snap.manifest_list);
		}
	}
	ApplyUpdatesToMetadata(mut_doc.get(), mut_root, table_change);

	// 4. Determine the new metadata file path
	// Convention: <metadata-dir>/<version_padded>-<uuid>.metadata.json
	// (e.g. 00001-58135e29-ffff-ffff-ffff-ffffffffffff.metadata.json → 00002-<new-uuid>.metadata.json)
	auto metadata_uuid = UUID::ToString(UUID::GenerateRandomUUID());
	// Derive metadata dir from old_metadata_location (strip the filename)
	auto last_slash = old_metadata_location.rfind('/');
	string metadata_dir;
	string old_filename;
	if (last_slash != string::npos) {
		metadata_dir = old_metadata_location.substr(0, last_slash);
		old_filename = old_metadata_location.substr(last_slash + 1);
	} else {
		metadata_dir = old_metadata_location;
	}
	// Parse version number from old filename if it follows <version>-<uuid>.metadata.json pattern
	int64_t next_version = 0;
	if (!old_filename.empty()) {
		auto dash_pos = old_filename.find('-');
		if (dash_pos != string::npos && dash_pos <= 10) {
			auto version_str = old_filename.substr(0, dash_pos);
			bool all_digits = !version_str.empty() &&
			                  std::all_of(version_str.begin(), version_str.end(), ::isdigit);
			if (all_digits) {
				try {
					next_version = std::stoll(version_str) + 1;
				} catch (...) {
					next_version = 0;
				}
			}
		}
	}
	// Zero-pad version to 5 digits: 00002-<uuid>.metadata.json
	char version_buf[16];
	snprintf(version_buf, sizeof(version_buf), "%05lld", (long long)next_version);
	auto new_metadata_location = metadata_dir + "/" + string(version_buf) + "-" + metadata_uuid + ".metadata.json";
	DUCKDB_LOG(context, IcebergLogType, "DynamoDB CommitTableUpdate: new_metadata='%s'", new_metadata_location);

	// 5. Add the old metadata location to the metadata-log
	auto *metadata_log = yyjson_mut_obj_get(mut_root, "metadata-log");
	if (!metadata_log || !yyjson_mut_is_arr(metadata_log)) {
		metadata_log = yyjson_mut_obj_add_arr(mut_doc.get(), mut_root, "metadata-log");
	}
	auto *log_entry = yyjson_mut_arr_add_obj(mut_doc.get(), metadata_log);
	// Use last-updated-ms from the old metadata as the timestamp
	auto *old_updated_ms = yyjson_obj_get(yyjson_doc_get_root(immut_doc.get()), "last-updated-ms");
	if (old_updated_ms) {
		yyjson_mut_obj_add_int(mut_doc.get(), log_entry, "timestamp-ms", yyjson_get_sint(old_updated_ms));
	}
	yyjson_mut_obj_add_strcpy(mut_doc.get(), log_entry, "metadata-file", old_metadata_location.c_str());

	// 6. Serialize the modified metadata JSON
	size_t json_len = 0;
	auto *json_str = yyjson_mut_write(mut_doc.get(), YYJSON_WRITE_PRETTY, &json_len);
	if (!json_str) {
		throw IOException("Failed to serialize updated metadata JSON");
	}
	string new_metadata_json(json_str, json_len);
	free(json_str);

	// 7. Write the new metadata JSON to S3
	DUCKDB_LOG(context, IcebergLogType, "DynamoDB CommitTableUpdate: new metadata JSON (first 2000 chars):\n%.2000s",
	           new_metadata_json.c_str());
	auto file_handle =
	    fs.OpenFile(new_metadata_location, FileOpenFlags::FILE_FLAGS_WRITE | FileOpenFlags::FILE_FLAGS_FILE_CREATE);
	file_handle->Write(const_cast<char *>(new_metadata_json.data()), new_metadata_json.size());
	file_handle->Close();
	DUCKDB_LOG(context, IcebergLogType, "DynamoDB CommitTableUpdate: wrote %llu bytes to '%s'",
	           (unsigned long long)new_metadata_json.size(), new_metadata_location);

	// 8. Update DynamoDB p.metadata_location with optimistic concurrency check
	UpdateMetadataLocation(context, catalog, namespace_items, table_name, old_metadata_location,
	                       new_metadata_location);
	DUCKDB_LOG(context, IcebergLogType, "DynamoDB CommitTableUpdate: DynamoDB updated successfully for '%s'",
	           table_name);
}

} // namespace duckdb
