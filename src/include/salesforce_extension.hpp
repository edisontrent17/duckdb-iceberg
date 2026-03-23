#pragma once

#include "duckdb.hpp"
#include "duckdb/parser/parsed_data/create_table_function_info.hpp"
#include "duckdb/main/secret/secret.hpp"

namespace duckdb {

struct SalesforceCredentials {
	string username;
	string password;
	string client_id;
	string client_secret;
	string login_url = "https://login.salesforce.com";
	string api_version = "v61.0";
};

class SalesforceExtension {
public:
	static TableFunctionSet GetSalesforceInternalScanFunction();
	static unique_ptr<BaseSecret> CreateSecretFunction(ClientContext &context, CreateSecretInput &input);
	static SalesforceCredentials ResolveCredentialsFromSecretOrConfig(ClientContext &context, const string &secret_name,
	                                                                  const case_insensitive_map_t<Value> *options);
	static vector<string> ListQueryableObjects(ClientContext &context, const SalesforceCredentials &credentials);
};

} // namespace duckdb
