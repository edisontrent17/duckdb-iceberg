#include "storage/catalog/salesforce_table_set.hpp"

#include "storage/catalog/salesforce_schema_entry.hpp"
#include "storage/catalog/salesforce_table_entry.hpp"
#include "duckdb/parser/column_list.hpp"
#include "duckdb/parser/parsed_data/create_table_info.hpp"

namespace duckdb {

SalesforceTableSet::SalesforceTableSet(SalesforceSchemaEntry &schema_p, SalesforceCredentials credentials_p)
    : schema(schema_p), credentials(std::move(credentials_p)) {
}

SalesforceTableInfo &SalesforceTableSet::CreateInfoIfNeeded(const string &object_name) {
	auto it = entries.find(object_name);
	if (it != entries.end()) {
		return it->second;
	}
	auto inserted = entries.emplace(object_name, SalesforceTableInfo(object_name));
	return inserted.first->second;
}

CatalogEntry &SalesforceTableSet::GetOrCreateEntry(SalesforceTableInfo &table_info) {
	if (!table_info.entry) {
		CreateTableInfo info(schema, table_info.object_name);
		vector<ColumnDefinition> columns;
		columns.emplace_back("record", LogicalType::VARCHAR);
		info.columns = ColumnList(std::move(columns));
		table_info.entry =
		    make_uniq<SalesforceTableEntry>(schema.ParentCatalog(), schema, info, table_info.object_name, credentials);
	}
	return *table_info.entry;
}

void SalesforceTableSet::LoadEntries(ClientContext &context) {
	if (loaded) {
		return;
	}
	auto objects = SalesforceExtension::ListQueryableObjects(context, credentials);
	for (auto &object_name : objects) {
		CreateInfoIfNeeded(object_name);
	}
	loaded = true;
}

void SalesforceTableSet::Scan(ClientContext &context, const std::function<void(CatalogEntry &)> &callback) {
	lock_guard<mutex> guard(entry_lock);
	LoadEntries(context);
	for (auto &entry : entries) {
		callback(GetOrCreateEntry(entry.second));
	}
}

optional_ptr<CatalogEntry> SalesforceTableSet::GetEntry(ClientContext &context, const EntryLookupInfo &lookup) {
	lock_guard<mutex> guard(entry_lock);
	LoadEntries(context);
	auto it = entries.find(lookup.GetEntryName());
	if (it == entries.end()) {
		return nullptr;
	}
	return &GetOrCreateEntry(it->second);
}

} // namespace duckdb
