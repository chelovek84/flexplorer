# Tests

| Command | What it checks | Needs |
|---|---|---|
| `make test` | S3 SigV4 signatures match botocore byte for byte; helpers, XML, connection strings, local file operations | `python3-botocore` (skipped without it) |
| `make test-gui` | The real app, driven step by step: connect, browse, upload/download files and folders, conflicts, rename, delete, share links, filter, sort, Trash, themes | a display, `python3-botocore` |
| `make test-live` | Every backend operation against real servers, including a 70 MB multipart upload | the variables below |

## Live test

The live test works in a new `flexplorer-test-XXXXXX/` folder in the bucket or container you name, and deletes it afterwards. Nothing else is touched, and that is enforced, so it's safe on a bucket with real data:

- the test stops before any write if that folder already exists;
- every write, copy and delete goes through a guard that ends the program *before sending anything* if the path is outside the test folder (`backend_test --guard-check` proves it);
- the bucket root and each top-level folder are listed before and after, and the test fails if anything differs.

```sh
# S3 or S3-compatible
export FLEX_TEST_S3_ENDPOINT=https://s3.eu-central-1.wasabisys.com   # empty for AWS
export FLEX_TEST_S3_ACCESS_KEY=...
export FLEX_TEST_S3_SECRET_KEY=...
export FLEX_TEST_S3_BUCKET=my-bucket
# export FLEX_TEST_S3_REGION=...        # if the endpoint doesn't contain it
# export FLEX_TEST_S3_PATH_STYLE=0      # virtual-hosted URLs

# Azure Blob (or Azurite: UseDevelopmentStorage=true)
export FLEX_TEST_AZURE_CONNECTION_STRING='DefaultEndpointsProtocol=https;AccountName=...;AccountKey=...'
export FLEX_TEST_AZURE_CONTAINER=my-container

make test-live
```

Local emulators work too:

```sh
# MinIO (S3)
minio server /tmp/minio-data     # then: FLEX_TEST_S3_ENDPOINT=http://127.0.0.1:9000, keys minioadmin/minioadmin
# Azurite (Azure)
npx azurite-blob --location /tmp/azurite --skipApiVersionCheck
                                 # then: FLEX_TEST_AZURE_CONNECTION_STRING=UseDevelopmentStorage=true
```

Any S3 server works for the S3 part, including the fake one used by `make test-gui`:

```sh
python3 tests/fake_s3.py 9555 /tmp/fake-s3 &     # keys test / testsecret
mkdir -p /tmp/fake-s3/testbucket
FLEX_TEST_S3_ENDPOINT=http://127.0.0.1:9555 FLEX_TEST_S3_ACCESS_KEY=test \
  FLEX_TEST_S3_SECRET_KEY=testsecret FLEX_TEST_S3_BUCKET=testbucket make test-live
```
