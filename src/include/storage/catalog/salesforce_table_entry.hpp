#pragma once

#include "duckdb/catalog/catalog_entry/table_catalog_entry.hpp"
#include "duckdb/parser/parsed_data/create_table_info.hpp"
#include "salesforce_extension.hpp"

namespace duckdb {

class SalesforceTableEntry : public TableCatalogEntry {
public:
	SalesforceTableEntry(Catalog &catalog, SchemaCatalogEntry &schema, CreateTableInfo &info, const string &object_name,
	                     SalesforceCredentials credentials);
	~SalesforceTableEntry() override;

public:
	unique_ptr<BaseStatistics> GetStatistics(ClientContext &context, column_t column_id) override;
	TableFunction GetScanFunction(ClientContext &context, unique_ptr<FunctionData> &bind_data) override;
	TableFunction GetScanFunction(ClientContext &context, unique_ptr<FunctionData> &bind_data,
	                              const EntryLookupInfo &lookup) override;
	TableStorageInfo GetStorageInfo(ClientContext &context) override;

private:
	string object_name;
	SalesforceCredentials credentials;
};

} // namespace duckdb
