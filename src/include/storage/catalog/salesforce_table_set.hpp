#pragma once

#include "duckdb/catalog/catalog_entry.hpp"
#include "duckdb/common/mutex.hpp"
#include "duckdb/common/unordered_map.hpp"
#include "salesforce_extension.hpp"

namespace duckdb {

class SalesforceSchemaEntry;

struct SalesforceTableInfo {
	explicit SalesforceTableInfo(string object_name_p) : object_name(std::move(object_name_p)) {
	}

	string object_name;
	unique_ptr<CatalogEntry> entry;
};

class SalesforceTableSet {
public:
	SalesforceTableSet(SalesforceSchemaEntry &schema_p, SalesforceCredentials credentials_p);

public:
	void Scan(ClientContext &context, const std::function<void(CatalogEntry &)> &callback);
	optional_ptr<CatalogEntry> GetEntry(ClientContext &context, const EntryLookupInfo &lookup);

private:
	void LoadEntries(ClientContext &context);
	SalesforceTableInfo &CreateInfoIfNeeded(const string &object_name);
	CatalogEntry &GetOrCreateEntry(SalesforceTableInfo &table_info);

private:
	SalesforceSchemaEntry &schema;
	SalesforceCredentials credentials;
	mutex entry_lock;
	bool loaded = false;
	case_insensitive_map_t<SalesforceTableInfo> entries;
};

} // namespace duckdb
