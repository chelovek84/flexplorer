#!/usr/bin/env python3
"""sigv4_test.py ./flexplorer - check FLExplorer's S3 request signing against
botocore (the AWS SDK for Python), with no network.

For each case the app signs a request ("flexplorer --sigv4-test ...") and
prints the URL and headers it would send; botocore signs the same request at
the same moment, and the two Authorization headers must be identical.
Skipped (exit 0) if botocore isn't installed.
"""
import datetime
import subprocess
import sys
from unittest import mock

try:
    import botocore.auth
    from botocore.awsrequest import AWSRequest
    from botocore.credentials import Credentials
except ImportError:
    print("skip  sigv4: botocore is not installed (pip install botocore)")
    sys.exit(0)

EMPTY = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
AK, SK = "AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"
EPOCH = 1762881600  # 2025-11-11 17:20:00 UTC

CASES = [
    # endpoint, region, method, bucket, key, query
    ("https://s3.eu-central-1.wasabisys.com", "", "GET", "", "", []),
    ("https://s3.eu-central-1.wasabisys.com", "", "GET", "gosport", "",
     ["list-type=2", "delimiter=/", "prefix=videos/2024 summer/", "max-keys=1000"]),
    ("http://127.0.0.1:9000", "us-east-1", "GET", "photos", "a b/c+d/ü ñ.jpg", []),
    ("http://127.0.0.1:9000", "us-east-1", "HEAD", "photos", "weird (1)!*'~.txt", []),
    ("https://s3.us-west-2.amazonaws.com", "", "DELETE", "my.bucket", "dir/file", []),
    ("https://s3.us-west-2.amazonaws.com", "", "GET", "b", "",
     ["list-type=2", "continuation-token=1ueGcxLPRx1Tr/XYExHnhbYLgveDs2J/wm36Hy4vbOwM=", "prefix="]),
    ("https://example.r2.cloudflarestorage.com", "auto", "POST", "b", "big.iso", ["uploads="]),
    ("https://example.r2.cloudflarestorage.com", "auto", "PUT", "b", "big.iso",
     ["partNumber=3", "uploadId=VXBsb2FkIElEIGZvciA2aWWpbmcncyBteS1tb3ZpZS5tMnRzIHVwbG9hZA"]),
]


def run_app(app, ep, region, method, bucket, key, query):
    out = subprocess.run([app, "--sigv4-test", ep, region, AK, SK, method, bucket, key, str(EPOCH)] + query,
                         capture_output=True, text=True, check=True).stdout
    url, headers = None, {}
    for line in out.splitlines():
        if line.startswith("URL "):
            url = line[4:]
        elif line.startswith("H "):
            k, v = line[2:].split(": ", 1)
            headers[k] = v
    return url, headers


def region_of(ep, region):
    if region:
        return region
    host = ep.split("://", 1)[1]
    for label in host.split("."):
        parts = label.split("-")
        if len(parts) >= 3 and len(parts[0]) == 2 and parts[-1].isdigit():
            return label
    return "us-east-1"


def main():
    app = sys.argv[1] if len(sys.argv) > 1 else "./flexplorer"
    fixed = datetime.datetime.fromtimestamp(EPOCH, datetime.timezone.utc).replace(tzinfo=None)
    failed = 0
    for ep, region, method, bucket, key, query in CASES:
        url, headers = run_app(app, ep, region, method, bucket, key, query)
        req = AWSRequest(method=method, url=url, headers={
            "x-amz-date": headers["x-amz-date"],
            "x-amz-content-sha256": headers["x-amz-content-sha256"],
        })
        auth = botocore.auth.S3SigV4Auth(Credentials(AK, SK), "s3", region_of(ep, region))
        with mock.patch.object(botocore.auth, "get_current_datetime", return_value=fixed):
            auth.add_auth(req)
        want = req.headers["Authorization"]
        got = headers.get("Authorization")
        what = f"{method} {url}"
        if got == want:
            print(f"ok    sigv4 {what}")
        else:
            failed += 1
            print(f"FAIL  sigv4 {what}\n      app:      {got}\n      botocore: {want}")
    print(f"{len(CASES) - failed}/{len(CASES)} signatures match botocore")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
