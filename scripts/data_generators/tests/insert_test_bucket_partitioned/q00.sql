CREATE or REPLACE TABLE default.insert_test_bucket_partitioned (
	col1 integer,
	col2 string,
	col3 date
)
USING iceberg
PARTITIONED BY (bucket(4, col1))
