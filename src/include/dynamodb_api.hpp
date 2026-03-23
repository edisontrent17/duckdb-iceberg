#pragma once

#include "duckdb/common/types.hpp"
#include "catalog_api.hpp"
#include "rest_catalog/objects/load_table_result.hpp"
#include "rest_catalog/objects/table_identifier.hpp"
#include "rest_catalog/objects/commit_table_request.hpp"

namespace duckdb {

class IcebergCatalog;
class IcebergSchemaEntry;

class DynamoDBAPI {
public:
	//! List all namespaces in the DynamoDB catalog table
	static vector<IRCAPISchema> GetSchemas(ClientContext &context, IcebergCatalog &catalog,
	                                       const vector<string> &parent);

	//! Verify if a namespace exists
	static bool VerifySchemaExistence(ClientContext &context, IcebergCatalog &catalog, const string &schema);

	//! List all tables in a given namespace
	static vector<rest_api_objects::TableIdentifier> GetTables(ClientContext &context, IcebergCatalog &catalog,
	                                                           const IcebergSchemaEntry &schema);

	//! Get table metadata (reads metadata_location from DynamoDB, then reads metadata JSON from S3)
	static APIResult<unique_ptr<const rest_api_objects::LoadTableResult>>
	GetTable(ClientContext &context, IcebergCatalog &catalog, const IcebergSchemaEntry &schema,
	         const string &table_name);

	//! Commit a table update by writing new metadata JSON to S3 and updating DynamoDB
	static void CommitTableUpdate(ClientContext &context, IcebergCatalog &catalog,
	                              const vector<string> &namespace_items, const string &table_name,
	                              const string &old_metadata_location,
	                              const rest_api_objects::CommitTableRequest &table_change);

	//! Execute a DynamoDB API operation via HTTP POST with SigV4 signing
	static unique_ptr<HTTPResponse> ExecuteDynamoDBRequest(ClientContext &context, IcebergCatalog &catalog,
	                                                       const string &operation, const string &json_body);

	//! Build the table identifier string (namespace.tablename) used as DynamoDB partition key
	static string BuildTableIdentifier(const vector<string> &namespace_items, const string &table_name);

private:
	//! Read the Iceberg metadata JSON file from S3 and construct a LoadTableResult
	static rest_api_objects::LoadTableResult ReadMetadataFromS3(ClientContext &context,
	                                                            const string &metadata_location);

	//! Extract a string attribute from DynamoDB's typed JSON format {"S": "value"}
	static string GetStringAttribute(yyjson_val *item, const char *attr_name);
};

} // namespace duckdb
