#include "metadata/iceberg_transform.hpp"
#include "duckdb/common/string_util.hpp"

namespace duckdb {

IcebergTransform::IcebergTransform() : raw_transform() {
	type = IcebergTransformType::INVALID;
}

IcebergTransform::IcebergTransform(const string &transform) : raw_transform(transform) {
	if (transform == "identity") {
		type = IcebergTransformType::IDENTITY;
	} else if (StringUtil::StartsWith(transform, "bucket")) {
		type = IcebergTransformType::BUCKET;
		D_ASSERT(transform[6] == '[');
		D_ASSERT(transform.back() == ']');
		auto start = transform.find('[');
		auto end = transform.rfind(']');
		auto digits = transform.substr(start + 1, end - start);
		modulo = std::stoi(digits);
	} else if (StringUtil::StartsWith(transform, "truncate")) {
		type = IcebergTransformType::TRUNCATE;
		D_ASSERT(transform[8] == '[');
		D_ASSERT(transform.back() == ']');
		auto start = transform.find('[');
		auto end = transform.rfind(']');
		auto digits = transform.substr(start + 1, end - start);
		width = std::stoi(digits);
	} else if (transform == "year") {
		type = IcebergTransformType::YEAR;
	} else if (transform == "month") {
		type = IcebergTransformType::MONTH;
	} else if (transform == "day") {
		type = IcebergTransformType::DAY;
	} else if (transform == "hour") {
		type = IcebergTransformType::HOUR;
	} else if (transform == "void") {
		type = IcebergTransformType::VOID;
	} else {
		throw NotImplementedException("Unrecognized transform ('%s')", transform);
	}
}

LogicalType IcebergTransform::GetBoundsType(const LogicalType &input) const {
	switch (type) {
	case IcebergTransformType::IDENTITY: {
		//! Appendix A: Avro Data Type Mappings
		switch (input.id()) {
		case LogicalTypeId::DATE:
			return LogicalType::INTEGER;
		case LogicalTypeId::TIME:
			return LogicalType::BIGINT;
		case LogicalTypeId::TIMESTAMP:
			return LogicalType::BIGINT;
		case LogicalTypeId::TIMESTAMP_TZ:
			return LogicalType::BIGINT;
		case LogicalTypeId::TIMESTAMP_NS:
			return LogicalType::BIGINT;
		case LogicalTypeId::DECIMAL:
			return LogicalType::BLOB;
		case LogicalTypeId::UUID:
			return LogicalType::BLOB;
		default:
			return input;
		}
	}
	case IcebergTransformType::BUCKET:
		return LogicalType::INTEGER;
	case IcebergTransformType::TRUNCATE:
		return input;
	case IcebergTransformType::YEAR:
	case IcebergTransformType::MONTH:
	case IcebergTransformType::DAY:
	case IcebergTransformType::HOUR:
		return LogicalType::INTEGER;
	case IcebergTransformType::VOID:
		return input;
	default:
		throw InvalidConfigurationException("Can't produce a result type for transform %s and input type %s",
		                                    raw_transform, input.ToString());
	}
}

LogicalType IcebergTransform::GetSerializedType(const LogicalType &input) const {
	switch (type) {
	case IcebergTransformType::IDENTITY:
		return input;
	case IcebergTransformType::BUCKET:
		return LogicalType::INTEGER;
	case IcebergTransformType::TRUNCATE:
		return input;
	case IcebergTransformType::YEAR:
	case IcebergTransformType::MONTH:
	case IcebergTransformType::DAY:
	case IcebergTransformType::HOUR:
		return LogicalType::INTEGER;
	case IcebergTransformType::VOID:
		return input;
	default:
		throw InvalidConfigurationException("Can't produce a result type for transform %s and input type %s",
		                                    raw_transform, input.ToString());
	}
}

// ---------------------------------------------------------------------------
// Iceberg Bucket: MurmurHash3_x86_32 with seed=0 (per the Iceberg spec)
// ---------------------------------------------------------------------------

static uint32_t IcebergMurmurHash3(const uint8_t *data, int32_t len) {
	const int32_t nblocks = len / 4;
	uint32_t h1 = 0; // seed = 0

	const uint32_t c1 = 0xcc9e2d51U;
	const uint32_t c2 = 0x1b873593U;

	for (int32_t i = 0; i < nblocks; i++) {
		// Read 4 bytes as little-endian uint32
		uint32_t k1 = static_cast<uint32_t>(data[i * 4]) | (static_cast<uint32_t>(data[i * 4 + 1]) << 8) |
		              (static_cast<uint32_t>(data[i * 4 + 2]) << 16) | (static_cast<uint32_t>(data[i * 4 + 3]) << 24);
		k1 *= c1;
		k1 = (k1 << 15) | (k1 >> 17);
		k1 *= c2;
		h1 ^= k1;
		h1 = (h1 << 13) | (h1 >> 19);
		h1 = h1 * 5 + 0xe6546b64U;
	}

	const uint8_t *tail = data + nblocks * 4;
	uint32_t k1 = 0;
	switch (len & 3) {
	case 3:
		k1 ^= static_cast<uint32_t>(tail[2]) << 16; // FALLTHROUGH
		/* fall through */
	case 2:
		k1 ^= static_cast<uint32_t>(tail[1]) << 8; // FALLTHROUGH
		/* fall through */
	case 1:
		k1 ^= static_cast<uint32_t>(tail[0]);
		k1 *= c1;
		k1 = (k1 << 15) | (k1 >> 17);
		k1 *= c2;
		h1 ^= k1;
	}

	h1 ^= static_cast<uint32_t>(len);
	h1 ^= h1 >> 16;
	h1 *= 0x85ebca6bU;
	h1 ^= h1 >> 13;
	h1 *= 0xc2b2ae35U;
	h1 ^= h1 >> 16;
	return h1;
}

static int32_t IcebergBucketInt32(int32_t v, int32_t num_buckets) {
	uint8_t bytes[4] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF),
	                    static_cast<uint8_t>((v >> 16) & 0xFF), static_cast<uint8_t>((v >> 24) & 0xFF)};
	return static_cast<int32_t>((IcebergMurmurHash3(bytes, 4) & 0x7FFFFFFFU) % static_cast<uint32_t>(num_buckets));
}

static int32_t IcebergBucketInt64(int64_t v, int32_t num_buckets) {
	uint8_t bytes[8] = {
	    static_cast<uint8_t>(v & 0xFF),        static_cast<uint8_t>((v >> 8) & 0xFF),
	    static_cast<uint8_t>((v >> 16) & 0xFF), static_cast<uint8_t>((v >> 24) & 0xFF),
	    static_cast<uint8_t>((v >> 32) & 0xFF), static_cast<uint8_t>((v >> 40) & 0xFF),
	    static_cast<uint8_t>((v >> 48) & 0xFF), static_cast<uint8_t>((v >> 56) & 0xFF)};
	return static_cast<int32_t>((IcebergMurmurHash3(bytes, 8) & 0x7FFFFFFFU) % static_cast<uint32_t>(num_buckets));
}

static int32_t IcebergBucketString(const string &s, int32_t num_buckets) {
	return static_cast<int32_t>((IcebergMurmurHash3(reinterpret_cast<const uint8_t *>(s.data()),
	                                                 static_cast<int32_t>(s.size())) &
	                              0x7FFFFFFFU) %
	                             static_cast<uint32_t>(num_buckets));
}

Value IcebergTransform::ComputePartitionValue(const Value &source_val, const LogicalType &source_type) const {
	if (source_val.IsNull()) {
		return Value(GetBoundsType(source_type));
	}
	switch (type) {
	case IcebergTransformType::IDENTITY: {
		// Convert to the Iceberg-serialized bounds type
		switch (source_type.id()) {
		case LogicalTypeId::DATE:
			return Value::INTEGER(source_val.GetValue<date_t>().days);
		case LogicalTypeId::TIMESTAMP:
			return Value::BIGINT(source_val.GetValue<timestamp_t>().value);
		case LogicalTypeId::TIMESTAMP_TZ:
			return Value::BIGINT(source_val.GetValue<timestamp_tz_t>().value);
		default:
			return source_val;
		}
	}
	case IcebergTransformType::BUCKET: {
		int32_t N = static_cast<int32_t>(modulo);
		switch (source_type.id()) {
		case LogicalTypeId::INTEGER:
			return Value::INTEGER(IcebergBucketInt32(source_val.GetValue<int32_t>(), N));
		case LogicalTypeId::DATE:
			return Value::INTEGER(IcebergBucketInt32(source_val.GetValue<date_t>().days, N));
		case LogicalTypeId::BIGINT:
			return Value::INTEGER(IcebergBucketInt64(source_val.GetValue<int64_t>(), N));
		case LogicalTypeId::TIMESTAMP:
			return Value::INTEGER(IcebergBucketInt64(source_val.GetValue<timestamp_t>().value, N));
		case LogicalTypeId::TIMESTAMP_TZ:
			return Value::INTEGER(IcebergBucketInt64(source_val.GetValue<timestamp_tz_t>().value, N));
		case LogicalTypeId::VARCHAR:
			return Value::INTEGER(IcebergBucketString(StringValue::Get(source_val), N));
		default:
			throw NotImplementedException("BUCKET transform not supported for type %s", source_type.ToString());
		}
	}
	case IcebergTransformType::YEAR:
		return YearTransform::ApplyTransform(source_val, *this);
	case IcebergTransformType::MONTH:
		return MonthTransform::ApplyTransform(source_val, *this);
	case IcebergTransformType::DAY:
		return DayTransform::ApplyTransform(source_val, *this);
	case IcebergTransformType::HOUR:
		return HourTransform::ApplyTransform(source_val, *this);
	case IcebergTransformType::TRUNCATE: {
		int32_t W = static_cast<int32_t>(width);
		switch (source_type.id()) {
		case LogicalTypeId::INTEGER: {
			int32_t v = source_val.GetValue<int32_t>();
			return Value::INTEGER(v - (((v % W) + W) % W));
		}
		case LogicalTypeId::BIGINT: {
			int64_t v = source_val.GetValue<int64_t>();
			int64_t Wl = W;
			return Value::BIGINT(v - (((v % Wl) + Wl) % Wl));
		}
		case LogicalTypeId::VARCHAR: {
			const auto &s = StringValue::Get(source_val);
			return Value(s.substr(0, MinValue<idx_t>(static_cast<idx_t>(W), s.size())));
		}
		default:
			throw NotImplementedException("TRUNCATE transform not supported for type %s", source_type.ToString());
		}
	}
	default:
		throw NotImplementedException("Transform '%s' not supported for partition value computation", raw_transform);
	}
}

} // namespace duckdb
