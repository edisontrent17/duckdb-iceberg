#include "storage/catalog/salesforce_table_entry.hpp"

#include "duckdb/catalog/catalog_entry/table_function_catalog_entry.hpp"
#include "duckdb/main/database.hpp"
#include "duckdb/parser/column_list.hpp"
#include "duckdb/parser/parsed_data/create_table_info.hpp"
#include "duckdb/parser/tableref/table_function_ref.hpp"
#include "duckdb/storage/table_storage_info.hpp"

namespace duckdb {

SalesforceTableEntry::SalesforceTableEntry(Catalog &catalog, SchemaCatalogEntry &schema, CreateTableInfo &info,
                                           const string &object_name,
                                           SalesforceCredentials credentials)
    : TableCatalogEntry(catalog, schema, info), object_name(object_name),
      credentials(std::move(credentials)) {
	this->internal = false;
}

SalesforceTableEntry::~SalesforceTableEntry() = default;

unique_ptr<BaseStatistics> SalesforceTableEntry::GetStatistics(ClientContext &context, column_t column_id) {
	(void)context;
	(void)column_id;
	return nullptr;
}

TableFunction SalesforceTableEntry::GetScanFunction(ClientContext &context, unique_ptr<FunctionData> &bind_data) {
	EntryLookupInfo lookup(CatalogType::TABLE_ENTRY, object_name);
	return GetScanFunction(context, bind_data, lookup);
}

TableFunction SalesforceTableEntry::GetScanFunction(ClientContext &context, unique_ptr<FunctionData> &bind_data,
                                                    const EntryLookupInfo &lookup) {
	(void)lookup;
	auto &db = DatabaseInstance::GetDatabase(context);
	auto &system_catalog = Catalog::GetSystemCatalog(db);
	auto transaction = CatalogTransaction::GetSystemTransaction(db);
	auto &default_schema = system_catalog.GetSchema(transaction, DEFAULT_SCHEMA);
	auto function_entry = default_schema.GetEntry(transaction, CatalogType::TABLE_FUNCTION_ENTRY, "salesforce_scan_internal");
	if (!function_entry) {
		throw InvalidInputException("Internal function 'salesforce_scan_internal' was not registered");
	}
	auto &function_set = function_entry->Cast<TableFunctionCatalogEntry>();
	auto table_function = function_set.functions.GetFunctionByArguments(
	    context, {LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	              LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR});

	vector<Value> inputs = {Value(object_name),       Value(credentials.username),  Value(credentials.password),
	                        Value(credentials.client_id), Value(credentials.client_secret), Value(credentials.login_url),
	                        Value(credentials.api_version)};
	named_parameter_map_t named_parameters;
	vector<LogicalType> return_types;
	vector<string> names;
	TableFunctionRef empty_ref;
	TableFunctionBindInput bind_input(inputs, named_parameters, return_types, names, nullptr, nullptr, table_function,
	                                  empty_ref);
	bind_data = table_function.bind(context, bind_input, return_types, names);
	return table_function;
}

TableStorageInfo SalesforceTableEntry::GetStorageInfo(ClientContext &context) {
	(void)context;
	TableStorageInfo info;
	return info;
}

} // namespace duckdb
