#include "salesforce_extension.hpp"

#include "api_utils.hpp"
#include "duckdb/catalog/catalog_transaction.hpp"
#include "duckdb/common/exception/http_exception.hpp"
#include "duckdb/common/string_util.hpp"
#include "duckdb/main/extension_helper.hpp"
#include "duckdb/main/secret/secret_manager.hpp"
#include "duckdb/parser/tableref/table_function_ref.hpp"
#include "yyjson.hpp"
#include <cstdlib>

using namespace duckdb_yyjson;

namespace duckdb {

namespace {

static string XWWWFormUrlEncode(const string &input) {
	string result;
	static const char *HEX_DIGIT = "0123456789ABCDEF";
	for (idx_t i = 0; i < input.size(); i++) {
		char ch = input[i];
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' ||
		    ch == '-' || ch == '~' || ch == '.') {
			result += ch;
		} else {
			result += '%';
			result += HEX_DIGIT[static_cast<unsigned char>(ch) >> 4];
			result += HEX_DIGIT[static_cast<unsigned char>(ch) & 15];
		}
	}
	return result;
}

static string RequireString(const case_insensitive_map_t<Value> &options, const string &key) {
	auto it = options.find(key);
	if (it == options.end() || it->second.IsNull()) {
		throw InvalidInputException("Missing required option '%s' for Salesforce configuration", key);
	}
	auto value = it->second.ToString();
	if (value.empty()) {
		throw InvalidInputException("Option '%s' for Salesforce configuration can not be empty", key);
	}
	return value;
}

static string GetOptionalString(const case_insensitive_map_t<Value> &options, const string &key,
                                const string &default_value) {
	auto it = options.find(key);
	if (it == options.end() || it->second.IsNull()) {
		return default_value;
	}
	auto value = it->second.ToString();
	if (value.empty()) {
		return default_value;
	}
	return value;
}

static pair<string, string> Authenticate(ClientContext &context, const SalesforceCredentials &credentials) {
	auto token_uri = StringUtil::Format("%s/services/oauth2/token", credentials.login_url);
	auto endpoint_builder = IRCEndpointBuilder::FromURL(token_uri);

	vector<string> params;
	params.push_back("grant_type=password");
	params.push_back(StringUtil::Format("%s=%s", XWWWFormUrlEncode("client_id"),
	                                    XWWWFormUrlEncode(credentials.client_id)));
	params.push_back(StringUtil::Format("%s=%s", XWWWFormUrlEncode("client_secret"),
	                                    XWWWFormUrlEncode(credentials.client_secret)));
	params.push_back(
	    StringUtil::Format("%s=%s", XWWWFormUrlEncode("username"), XWWWFormUrlEncode(credentials.username)));
	params.push_back(
	    StringUtil::Format("%s=%s", XWWWFormUrlEncode("password"), XWWWFormUrlEncode(credentials.password)));
	auto post_data = StringUtil::Join(params, "&");

	HTTPHeaders headers(*context.db);
	headers.Insert("Content-Type", "application/x-www-form-urlencoded");
	unique_ptr<HTTPClient> client;
	auto response = APIUtils::Request(RequestType::POST_REQUEST, context, endpoint_builder, client, headers, post_data);
	if (!response->Success()) {
		throw HTTPException(*response, "Salesforce authentication failed (HTTP %n)", int(response->status));
	}

	auto *doc = yyjson_read(response->body.c_str(), response->body.size(), 0);
	if (!doc) {
		throw InvalidInputException("Salesforce authentication response is not valid JSON");
	}
	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> doc_ptr(doc);
	auto *root = yyjson_doc_get_root(doc);

	auto *token_val = yyjson_obj_get(root, "access_token");
	auto *instance_url_val = yyjson_obj_get(root, "instance_url");
	if (!yyjson_is_str(token_val) || !yyjson_is_str(instance_url_val)) {
		throw InvalidInputException("Salesforce authentication response is missing access_token or instance_url");
	}
	return {string(yyjson_get_str(token_val)), string(yyjson_get_str(instance_url_val))};
}

static vector<string> FetchRows(ClientContext &context, const SalesforceCredentials &credentials, const string &object_name) {
	auto auth_result = Authenticate(context, credentials);
	auto access_token = auth_result.first;
	auto instance_url = auth_result.second;

	vector<string> rows;
	string soql = StringUtil::Format("SELECT FIELDS(STANDARD) FROM %s", object_name);
	string query_path = StringUtil::Format("%s/services/data/%s/query", instance_url, credentials.api_version);
	auto endpoint_builder = IRCEndpointBuilder::FromURL(query_path);
	endpoint_builder.SetParam("q", soql);

	HTTPHeaders headers(*context.db);
	headers.Insert("Authorization", StringUtil::Format("Bearer %s", access_token));
	headers.Insert("Accept", "application/json");

	while (true) {
		unique_ptr<HTTPClient> client;
		auto response = APIUtils::Request(RequestType::GET_REQUEST, context, endpoint_builder, client, headers, "");
		if (!response->Success()) {
			throw HTTPException(*response, "Salesforce query failed for object '%s' (HTTP %n)", object_name,
			                    int(response->status));
		}

		auto *doc = yyjson_read(response->body.c_str(), response->body.size(), 0);
		if (!doc) {
			throw InvalidInputException("Salesforce query response is not valid JSON");
		}
		std::unique_ptr<yyjson_doc, YyjsonDocDeleter> doc_ptr(doc);
		auto *root = yyjson_doc_get_root(doc);
		auto *records = yyjson_obj_get(root, "records");
		if (!yyjson_is_arr(records)) {
			throw InvalidInputException("Salesforce query response did not contain an array 'records'");
		}

		yyjson_val *record = nullptr;
		yyjson_arr_iter iter;
		yyjson_arr_iter_init(records, &iter);
		while ((record = yyjson_arr_iter_next(&iter)) != nullptr) {
			size_t json_len = 0;
			char *json_data = yyjson_val_write(record, 0, &json_len);
			if (!json_data) {
				throw InvalidInputException("Failed to serialize Salesforce record to JSON");
			}
			rows.emplace_back(json_data, json_len);
			free(json_data);
		}

		auto *done_val = yyjson_obj_get(root, "done");
		if (yyjson_is_true(done_val)) {
			break;
		}
		auto *next_url_val = yyjson_obj_get(root, "nextRecordsUrl");
		if (!yyjson_is_str(next_url_val)) {
			break;
		}
		auto next_url = string(yyjson_get_str(next_url_val));
		if (next_url.empty()) {
			break;
		}
		string absolute_next_url = StringUtil::StartsWith(next_url, "http") ? next_url : instance_url + next_url;
		endpoint_builder = IRCEndpointBuilder::FromURL(absolute_next_url);
	}

	return rows;
}

struct SalesforceScanBindData : public FunctionData {
	string object_name;
	SalesforceCredentials credentials;

	unique_ptr<FunctionData> Copy() const override {
		auto result = make_uniq<SalesforceScanBindData>();
		result->object_name = object_name;
		result->credentials = credentials;
		return std::move(result);
	}

	bool Equals(const FunctionData &other_p) const override {
		auto &other = other_p.Cast<SalesforceScanBindData>();
		return object_name == other.object_name && credentials.username == other.credentials.username &&
		       credentials.password == other.credentials.password && credentials.client_id == other.credentials.client_id &&
		       credentials.client_secret == other.credentials.client_secret &&
		       credentials.login_url == other.credentials.login_url &&
		       credentials.api_version == other.credentials.api_version;
	}
};

struct SalesforceScanGlobalState : public GlobalTableFunctionState {
	vector<string> rows;
	idx_t offset = 0;
};

static unique_ptr<FunctionData> SalesforceScanBind(ClientContext &context, TableFunctionBindInput &input,
                                                   vector<LogicalType> &return_types, vector<string> &names) {
	auto bind_data = make_uniq<SalesforceScanBindData>();
	bind_data->object_name = input.inputs[0].ToString();
	bind_data->credentials.username = input.inputs[1].ToString();
	bind_data->credentials.password = input.inputs[2].ToString();
	bind_data->credentials.client_id = input.inputs[3].ToString();
	bind_data->credentials.client_secret = input.inputs[4].ToString();
	bind_data->credentials.login_url = input.inputs[5].ToString();
	bind_data->credentials.api_version = input.inputs[6].ToString();

	if (bind_data->object_name.empty()) {
		throw InvalidInputException("Salesforce object name can not be empty");
	}
	names.emplace_back("record");
	return_types.emplace_back(LogicalType::VARCHAR);
	return std::move(bind_data);
}

static unique_ptr<GlobalTableFunctionState> SalesforceScanInit(ClientContext &context, TableFunctionInitInput &input) {
	auto global_state = make_uniq<SalesforceScanGlobalState>();
	auto &bind_data = input.bind_data->Cast<SalesforceScanBindData>();
	global_state->rows = FetchRows(context, bind_data.credentials, bind_data.object_name);
	return std::move(global_state);
}

static void SalesforceScanFunction(ClientContext &context, TableFunctionInput &data, DataChunk &output) {
	auto &global_state = data.global_state->Cast<SalesforceScanGlobalState>();
	auto write_count = MinValue<idx_t>(STANDARD_VECTOR_SIZE, global_state.rows.size() - global_state.offset);
	for (idx_t i = 0; i < write_count; i++) {
		auto &row_json = global_state.rows[global_state.offset + i];
		FlatVector::GetData<string_t>(output.data[0])[i] = StringVector::AddString(output.data[0], row_json);
	}
	global_state.offset += write_count;
	output.SetCardinality(write_count);
}

} // namespace

TableFunctionSet SalesforceExtension::GetSalesforceInternalScanFunction() {
	TableFunctionSet function_set("salesforce_scan_internal");
	TableFunction table_function({LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR,
	                              LogicalType::VARCHAR, LogicalType::VARCHAR, LogicalType::VARCHAR},
	                             SalesforceScanFunction, SalesforceScanBind, SalesforceScanInit);
	function_set.AddFunction(table_function);
	return function_set;
}

unique_ptr<BaseSecret> SalesforceExtension::CreateSecretFunction(ClientContext &context, CreateSecretInput &input) {
	(void)context;
	vector<string> prefix_paths;
	auto result = make_uniq<KeyValueSecret>(prefix_paths, "salesforce", "config", input.name);
	result->redact_keys = {"password", "client_id", "client_secret"};

	static const case_insensitive_set_t accepted {
	    "username", "password", "client_id", "client_secret", "login_url", "api_version"};
	for (auto &option : input.options) {
		if (!accepted.count(option.first)) {
			throw InvalidInputException("Unknown option '%s' for salesforce secret", option.first);
		}
		result->secret_map[option.first] = option.second.ToString();
	}

	for (auto &required : {"username", "password", "client_id", "client_secret"}) {
		if (!result->secret_map.count(required)) {
			throw InvalidInputException("Missing required option '%s' for salesforce secret", required);
		}
	}

	if (!result->secret_map.count("login_url")) {
		result->secret_map["login_url"] = "https://login.salesforce.com";
	}
	if (!result->secret_map.count("api_version")) {
		result->secret_map["api_version"] = "v61.0";
	}
	return std::move(result);
}

SalesforceCredentials SalesforceExtension::ResolveCredentialsFromSecretOrConfig(
    ClientContext &context, const string &secret_name, const case_insensitive_map_t<Value> *options) {
	SalesforceCredentials credentials;
	bool has_inline = false;
	case_insensitive_map_t<Value> local_options;
	if (options) {
		local_options = *options;
		has_inline = !local_options.empty();
	}
	if (!secret_name.empty() && has_inline) {
		throw InvalidInputException("Use either SECRET or inline Salesforce credentials, not both");
	}

	if (!secret_name.empty()) {
		auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);
		auto secret_entry = context.db->GetSecretManager().GetSecretByName(transaction, secret_name);
		if (!secret_entry) {
			throw InvalidInputException("Salesforce secret '%s' was not found", secret_name);
		}
		if (!StringUtil::CIEquals(secret_entry->secret->GetType(), "salesforce")) {
			throw InvalidInputException("Secret '%s' is type '%s', expected type 'salesforce'", secret_name,
			                            secret_entry->secret->GetType());
		}
		auto &kv_secret = dynamic_cast<const KeyValueSecret &>(*secret_entry->secret);
		credentials.username = kv_secret.TryGetValue("username", true).ToString();
		credentials.password = kv_secret.TryGetValue("password", true).ToString();
		credentials.client_id = kv_secret.TryGetValue("client_id", true).ToString();
		credentials.client_secret = kv_secret.TryGetValue("client_secret", true).ToString();
		auto login_url = kv_secret.TryGetValue("login_url");
		if (!login_url.IsNull()) {
			credentials.login_url = login_url.ToString();
		}
		auto api_version = kv_secret.TryGetValue("api_version");
		if (!api_version.IsNull()) {
			credentials.api_version = api_version.ToString();
		}
		return credentials;
	}

	if (!has_inline) {
		auto transaction = CatalogTransaction::GetSystemCatalogTransaction(context);
		auto match = context.db->GetSecretManager().LookupSecret(transaction, "", "salesforce");
		if (!match.HasMatch()) {
			throw InvalidInputException("No Salesforce credentials provided. Set SECRET or inline credentials.");
		}
		auto &kv_secret = dynamic_cast<const KeyValueSecret &>(*match.secret_entry->secret);
		credentials.username = kv_secret.TryGetValue("username", true).ToString();
		credentials.password = kv_secret.TryGetValue("password", true).ToString();
		credentials.client_id = kv_secret.TryGetValue("client_id", true).ToString();
		credentials.client_secret = kv_secret.TryGetValue("client_secret", true).ToString();
		auto login_url = kv_secret.TryGetValue("login_url");
		if (!login_url.IsNull()) {
			credentials.login_url = login_url.ToString();
		}
		auto api_version = kv_secret.TryGetValue("api_version");
		if (!api_version.IsNull()) {
			credentials.api_version = api_version.ToString();
		}
		return credentials;
	}

	credentials.username = RequireString(local_options, "username");
	credentials.password = RequireString(local_options, "password");
	credentials.client_id = RequireString(local_options, "client_id");
	credentials.client_secret = RequireString(local_options, "client_secret");
	credentials.login_url = GetOptionalString(local_options, "login_url", credentials.login_url);
	credentials.api_version = GetOptionalString(local_options, "api_version", credentials.api_version);
	return credentials;
}

vector<string> SalesforceExtension::ListQueryableObjects(ClientContext &context, const SalesforceCredentials &credentials) {
	auto auth_result = Authenticate(context, credentials);
	auto access_token = auth_result.first;
	auto instance_url = auth_result.second;

	auto endpoint_builder =
	    IRCEndpointBuilder::FromURL(StringUtil::Format("%s/services/data/%s/sobjects", instance_url, credentials.api_version));

	HTTPHeaders headers(*context.db);
	headers.Insert("Authorization", StringUtil::Format("Bearer %s", access_token));
	headers.Insert("Accept", "application/json");
	unique_ptr<HTTPClient> client;
	auto response = APIUtils::Request(RequestType::GET_REQUEST, context, endpoint_builder, client, headers, "");
	if (!response->Success()) {
		throw HTTPException(*response, "Salesforce metadata request failed (HTTP %n)", int(response->status));
	}

	auto *doc = yyjson_read(response->body.c_str(), response->body.size(), 0);
	if (!doc) {
		throw InvalidInputException("Salesforce metadata response is not valid JSON");
	}
	std::unique_ptr<yyjson_doc, YyjsonDocDeleter> doc_ptr(doc);
	auto *root = yyjson_doc_get_root(doc);
	auto *sobjects = yyjson_obj_get(root, "sobjects");
	if (!yyjson_is_arr(sobjects)) {
		throw InvalidInputException("Salesforce metadata response did not contain array 'sobjects'");
	}

	vector<string> result;
	yyjson_val *obj = nullptr;
	yyjson_arr_iter iter;
	yyjson_arr_iter_init(sobjects, &iter);
	while ((obj = yyjson_arr_iter_next(&iter)) != nullptr) {
		auto *name_val = yyjson_obj_get(obj, "name");
		auto *queryable_val = yyjson_obj_get(obj, "queryable");
		if (!yyjson_is_str(name_val) || !yyjson_is_bool(queryable_val)) {
			continue;
		}
		if (yyjson_is_true(queryable_val)) {
			result.emplace_back(yyjson_get_str(name_val));
		}
	}
	return result;
}

} // namespace duckdb
