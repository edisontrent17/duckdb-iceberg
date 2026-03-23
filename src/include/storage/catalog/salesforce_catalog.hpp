#pragma once

#include "duckdb/catalog/catalog.hpp"
#include "duckdb/parser/parsed_data/attach_info.hpp"
#include "duckdb/storage/storage_extension.hpp"
#include "salesforce_extension.hpp"

namespace duckdb {

class SalesforceSchemaEntry;

class SalesforceCatalog : public Catalog {
public:
	SalesforceCatalog(AttachedDatabase &db_p, SalesforceCredentials credentials_p, const string &default_schema_p);
	~SalesforceCatalog() override;

public:
	static unique_ptr<Catalog> Attach(optional_ptr<StorageExtensionInfo> storage_info, ClientContext &context,
	                                  AttachedDatabase &db, const string &name, AttachInfo &info,
	                                  AttachOptions &options);

public:
	void Initialize(bool load_builtin) override;
	string GetCatalogType() override;
	string GetDefaultSchema() const override;
	optional_ptr<CatalogEntry> CreateSchema(CatalogTransaction transaction, CreateSchemaInfo &info) override;
	optional_ptr<SchemaCatalogEntry> LookupSchema(CatalogTransaction transaction, const EntryLookupInfo &schema_lookup,
	                                              OnEntryNotFound if_not_found) override;
	void ScanSchemas(ClientContext &context, std::function<void(SchemaCatalogEntry &)> callback) override;
	void DropSchema(ClientContext &context, DropInfo &info) override;
	PhysicalOperator &PlanCreateTableAs(ClientContext &context, PhysicalPlanGenerator &planner, LogicalCreateTable &op,
	                                    PhysicalOperator &plan) override;
	PhysicalOperator &PlanInsert(ClientContext &context, PhysicalPlanGenerator &planner, LogicalInsert &op,
	                             optional_ptr<PhysicalOperator> plan) override;
	PhysicalOperator &PlanDelete(ClientContext &context, PhysicalPlanGenerator &planner, LogicalDelete &op,
	                             PhysicalOperator &plan) override;
	PhysicalOperator &PlanUpdate(ClientContext &context, PhysicalPlanGenerator &planner, LogicalUpdate &op,
	                             PhysicalOperator &plan) override;
	DatabaseSize GetDatabaseSize(ClientContext &context) override;
	bool InMemory() override;
	string GetDBPath() override;
	CatalogLookupBehavior CatalogTypeLookupRule(CatalogType type) const override;
	bool CheckAmbiguousCatalogOrSchema(ClientContext &context, const string &schema) override;

public:
	const SalesforceCredentials credentials;

private:
	string default_schema;
	unique_ptr<SalesforceSchemaEntry> schema_entry;
};

} // namespace duckdb
