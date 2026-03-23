#include "storage/catalog/salesforce_schema_entry.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/parser/parsed_data/alter_info.hpp"

namespace duckdb {

SalesforceSchemaEntry::SalesforceSchemaEntry(Catalog &catalog, CreateSchemaInfo &info, SalesforceCredentials credentials_p)
    : SchemaCatalogEntry(catalog, info), table_set(*this, std::move(credentials_p)) {
}

SalesforceSchemaEntry::~SalesforceSchemaEntry() = default;

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateTable(CatalogTransaction transaction, BoundCreateTableInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateFunction(CatalogTransaction transaction, CreateFunctionInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateIndex(CatalogTransaction transaction, CreateIndexInfo &info,
                                                              TableCatalogEntry &table) {
	(void)transaction;
	(void)info;
	(void)table;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateView(CatalogTransaction transaction, CreateViewInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateSequence(CatalogTransaction transaction, CreateSequenceInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateTableFunction(CatalogTransaction transaction,
                                                                      CreateTableFunctionInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateCopyFunction(CatalogTransaction transaction,
                                                                     CreateCopyFunctionInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreatePragmaFunction(CatalogTransaction transaction,
                                                                       CreatePragmaFunctionInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateCollation(CatalogTransaction transaction,
                                                                  CreateCollationInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::CreateType(CatalogTransaction transaction, CreateTypeInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

void SalesforceSchemaEntry::Alter(CatalogTransaction transaction, AlterInfo &info) {
	(void)transaction;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

void SalesforceSchemaEntry::Scan(ClientContext &context, CatalogType type,
                                 const std::function<void(CatalogEntry &)> &callback) {
	if (type != CatalogType::TABLE_ENTRY && type != CatalogType::VIEW_ENTRY) {
		return;
	}
	table_set.Scan(context, callback);
}

void SalesforceSchemaEntry::Scan(CatalogType type, const std::function<void(CatalogEntry &)> &callback) {
	(void)type;
	(void)callback;
	throw NotImplementedException("Scan without context not supported");
}

void SalesforceSchemaEntry::DropEntry(ClientContext &context, DropInfo &info) {
	(void)context;
	(void)info;
	throw BinderException("Salesforce catalog is read-only");
}

optional_ptr<CatalogEntry> SalesforceSchemaEntry::LookupEntry(CatalogTransaction transaction,
                                                              const EntryLookupInfo &lookup_info) {
	if (lookup_info.GetCatalogType() != CatalogType::TABLE_ENTRY && lookup_info.GetCatalogType() != CatalogType::VIEW_ENTRY) {
		return nullptr;
	}
	return table_set.GetEntry(transaction.GetContext(), lookup_info);
}

} // namespace duckdb
