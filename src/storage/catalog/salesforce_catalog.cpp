#include "storage/catalog/salesforce_catalog.hpp"
#include "storage/catalog/salesforce_schema_entry.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/parser/parsed_data/create_schema_info.hpp"
#include "duckdb/parser/parsed_data/drop_info.hpp"

namespace duckdb {

SalesforceCatalog::SalesforceCatalog(AttachedDatabase &db_p, SalesforceCredentials credentials_p,
                                     const string &default_schema_p)
    : Catalog(db_p), credentials(std::move(credentials_p)),
      default_schema(default_schema_p.empty() ? DEFAULT_SCHEMA : default_schema_p) {
	CreateSchemaInfo info;
	info.schema = this->default_schema;
	schema_entry = make_uniq<SalesforceSchemaEntry>(*this, info, credentials);
}

SalesforceCatalog::~SalesforceCatalog() = default;

unique_ptr<Catalog> SalesforceCatalog::Attach(optional_ptr<StorageExtensionInfo> storage_info, ClientContext &context,
                                              AttachedDatabase &db, const string &name, AttachInfo &info,
                                              AttachOptions &options) {
	(void)storage_info;
	(void)name;
	(void)options;

	string secret_name;
	string default_schema;
	case_insensitive_map_t<Value> inline_options;
	for (auto &entry : info.options) {
		auto option = StringUtil::Lower(entry.first);
		if (option == "type" || option == "read_only") {
			continue;
		}
		if (option == "secret") {
			secret_name = entry.second.ToString();
		} else if (option == "default_schema") {
			default_schema = entry.second.ToString();
		} else {
			inline_options[option] = entry.second;
		}
	}

	auto credentials = SalesforceExtension::ResolveCredentialsFromSecretOrConfig(
	    context, secret_name, inline_options.empty() ? nullptr : &inline_options);
	return make_uniq<SalesforceCatalog>(db, std::move(credentials), default_schema);
}

void SalesforceCatalog::Initialize(bool load_builtin) {
	(void)load_builtin;
}

string SalesforceCatalog::GetCatalogType() {
	return "salesforce";
}

string SalesforceCatalog::GetDefaultSchema() const {
	return default_schema;
}

optional_ptr<CatalogEntry> SalesforceCatalog::CreateSchema(CatalogTransaction transaction, CreateSchemaInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<SchemaCatalogEntry> SalesforceCatalog::LookupSchema(CatalogTransaction transaction,
                                                                 const EntryLookupInfo &schema_lookup,
                                                                 OnEntryNotFound if_not_found) {
	(void)transaction;
	if (schema_lookup.GetEntryName() == default_schema ||
	    (schema_lookup.GetEntryName() == DEFAULT_SCHEMA && default_schema != DEFAULT_SCHEMA)) {
		return schema_entry.get();
	}
	if (if_not_found == OnEntryNotFound::RETURN_NULL) {
		return nullptr;
	}
	throw CatalogException("Schema with name \"%s\" not found", schema_lookup.GetEntryName());
}

void SalesforceCatalog::ScanSchemas(ClientContext &context, std::function<void(SchemaCatalogEntry &)> callback) {
	(void)context;
	callback(*schema_entry);
}

void SalesforceCatalog::DropSchema(ClientContext &context, DropInfo &info) {
	(void)context;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

PhysicalOperator &SalesforceCatalog::PlanCreateTableAs(ClientContext &context, PhysicalPlanGenerator &planner,
                                                       LogicalCreateTable &op, PhysicalOperator &plan) {
	(void)context;
	(void)planner;
	(void)op;
	(void)plan;
	throw BinderException("Salesforce catalog is read-only");
}

PhysicalOperator &SalesforceCatalog::PlanInsert(ClientContext &context, PhysicalPlanGenerator &planner, LogicalInsert &op,
                                                optional_ptr<PhysicalOperator> plan) {
	(void)context;
	(void)planner;
	(void)op;
	(void)plan;
	throw BinderException("Salesforce catalog is read-only");
}

PhysicalOperator &SalesforceCatalog::PlanDelete(ClientContext &context, PhysicalPlanGenerator &planner, LogicalDelete &op,
                                                PhysicalOperator &plan) {
	(void)context;
	(void)planner;
	(void)op;
	(void)plan;
	throw BinderException("Salesforce catalog is read-only");
}

PhysicalOperator &SalesforceCatalog::PlanUpdate(ClientContext &context, PhysicalPlanGenerator &planner, LogicalUpdate &op,
                                                PhysicalOperator &plan) {
	(void)context;
	(void)planner;
	(void)op;
	(void)plan;
	throw BinderException("Salesforce catalog is read-only");
}

DatabaseSize SalesforceCatalog::GetDatabaseSize(ClientContext &context) {
	(void)context;
	DatabaseSize size;
	return size;
}

bool SalesforceCatalog::InMemory() {
	return false;
}

string SalesforceCatalog::GetDBPath() {
	return "";
}

CatalogLookupBehavior SalesforceCatalog::CatalogTypeLookupRule(CatalogType type) const {
	switch (type) {
	case CatalogType::TABLE_FUNCTION_ENTRY:
	case CatalogType::SCALAR_FUNCTION_ENTRY:
	case CatalogType::AGGREGATE_FUNCTION_ENTRY:
		return CatalogLookupBehavior::NEVER_LOOKUP;
	default:
		return CatalogLookupBehavior::STANDARD;
	}
}

bool SalesforceCatalog::CheckAmbiguousCatalogOrSchema(ClientContext &context, const string &schema) {
	(void)context;
	(void)schema;
	return false;
}

} // namespace duckdb
