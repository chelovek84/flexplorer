#!/usr/bin/env python3
"""fake_s3.py [PORT] [DATA_DIR] - a tiny S3 server for testing FLExplorer.

Stores buckets as folders under DATA_DIR. Speaks the parts of the S3 REST
API the app uses (path-style URLs): ListBuckets, ListObjectsV2, Head/Get/Put/
Delete object, CopyObject, DeleteObjects, multipart upload, Create/Delete
bucket. Every request's SigV4 signature is checked with botocore, so a
signing mistake in the app fails here just like on real S3.

Credentials: access key "test", secret "testsecret", region "us-east-1".
Not for real use: single user, no locking, no persistence guarantees.
"""
import datetime
import hashlib
import html
import http.server
import os
import shutil
import socketserver
import sys
import urllib.parse
import uuid
from email.utils import formatdate

try:
    import botocore.auth
    from botocore.awsrequest import AWSRequest
    from botocore.credentials import Credentials
except ImportError:
    botocore = None

AK, SK, REGION = "test", "testsecret", "us-east-1"
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 9555
ROOT = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else "/tmp/fake-s3")
UPLOADS = {}  # upload id -> {part number: bytes}
os.makedirs(ROOT, exist_ok=True)

if os.environ.get("FAKE_S3_SEED"):
    # A small bucket for the GUI self-test.
    os.makedirs(os.path.join(ROOT, "testbucket"), exist_ok=True)
    os.makedirs(os.path.join(ROOT, "media"), exist_ok=True)
    seed = {"docs/a.txt": 1200, "docs/b.txt": 800, "videos/2024/x.mp4": 90000, "videos/y.mp4": 50000,
            "notes.txt": 955, "report 2026.pdf": 383000, "photo 1.jpg": 81000, "photo 2.jpg": 527000,
            "photo 10.jpg": 108000, "archive.tar.gz": 741000, "song.mp3": 289000, "main.cpp": 35600}
    for k, n in seed.items():
        with open(os.path.join(ROOT, "testbucket", urllib.parse.quote(k, safe="")), "wb") as f:
            f.write(os.urandom(n))


def iso(ts):
    return datetime.datetime.fromtimestamp(ts, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.000Z")


def obj_path(bucket, key):
    # Keys are stored URL-quoted, one file per object, so "a/" and "a" can coexist.
    return os.path.join(ROOT, bucket, urllib.parse.quote(key, safe=""))


def keys(bucket):
    d = os.path.join(ROOT, bucket)
    out = []
    for n in os.listdir(d):
        p = os.path.join(d, n)
        st = os.stat(p)
        out.append((urllib.parse.unquote(n), st.st_size, st.st_mtime))
    return sorted(out)


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        if os.environ.get("FAKE_S3_VERBOSE"):
            sys.stderr.write("fake-s3: " + fmt % args + "\n")

    # ---- plumbing
    def reply(self, code, body=b"", ctype="application/xml", headers=None):
        if isinstance(body, str):
            body = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def error(self, code, s3code, msg):
        self.reply(code, f"<?xml version=\"1.0\"?><Error><Code>{s3code}</Code><Message>{html.escape(msg)}</Message></Error>")

    def read_body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.rfile.read(n) if n else b""

    def check_auth(self, body):
        if botocore is None:
            return True
        auth = self.headers.get("Authorization", "")
        if not auth.startswith("AWS4-HMAC-SHA256 "):
            q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query)
            if "X-Amz-Signature" in q:
                return self.check_presigned(q)
            self.error(403, "AccessDenied", "Anonymous access is not allowed")
            return False
        parts = dict(p.strip().split("=", 1) for p in auth[len("AWS4-HMAC-SHA256 "):].split(","))
        cred = parts["Credential"].split("/")
        if cred[0] != AK:
            self.error(403, "InvalidAccessKeyId", "The AWS Access Key Id you provided does not exist in our records.")
            return False
        signed = parts["SignedHeaders"].split(";")
        payload = self.headers.get("x-amz-content-sha256", "")
        if payload not in ("UNSIGNED-PAYLOAD", "") and payload != hashlib.sha256(body).hexdigest():
            self.error(400, "XAmzContentSHA256Mismatch", "The provided 'x-amz-content-sha256' header does not match")
            return False
        req = AWSRequest(method=self.command, url=f"http://{self.headers['Host']}{self.path}",
                         headers={h: self.headers[h] for h in signed if h != "host"})
        req.headers["Host"] = self.headers["Host"]
        stamp = datetime.datetime.strptime(self.headers["x-amz-date"], "%Y%m%dT%H%M%SZ")
        a = botocore.auth.S3SigV4Auth(Credentials(AK, SK), "s3", cred[2])
        a.payload = lambda r: payload  # its hash was checked above
        from unittest import mock
        with mock.patch.object(botocore.auth, "get_current_datetime", return_value=stamp):
            a.add_auth(req)
        want = req.headers["Authorization"].split("Signature=")[1]
        if want != parts["Signature"]:
            self.error(403, "SignatureDoesNotMatch", "The request signature we calculated does not match the signature you provided.")
            return False
        return True

    def check_presigned(self, q):
        # Good enough for tests: recompute with botocore's query signer.
        cred = q["X-Amz-Credential"][0].split("/")
        if cred[0] != AK:
            self.error(403, "InvalidAccessKeyId", "unknown key")
            return False
        url = urllib.parse.urlsplit(self.path)
        rest = [(k, v) for k, v in urllib.parse.parse_qsl(url.query, keep_blank_values=True)
                if k != "X-Amz-Signature"]
        stamp = datetime.datetime.strptime(q["X-Amz-Date"][0], "%Y%m%dT%H%M%SZ")
        req = AWSRequest(method="GET", url=f"http://{self.headers['Host']}{url.path}")
        a = botocore.auth.S3SigV4QueryAuth(Credentials(AK, SK), "s3", cred[2], expires=int(q["X-Amz-Expires"][0]))
        from unittest import mock
        with mock.patch.object(botocore.auth, "get_current_datetime", return_value=stamp):
            a.add_auth(req)
        want = urllib.parse.parse_qs(urllib.parse.urlsplit(req.url).query)["X-Amz-Signature"][0]
        if want != q["X-Amz-Signature"][0]:
            self.error(403, "SignatureDoesNotMatch", "presigned signature mismatch")
            return False
        return True

    def route(self):
        u = urllib.parse.urlsplit(self.path)
        q = urllib.parse.parse_qs(u.query, keep_blank_values=True)
        path = urllib.parse.unquote(u.path)
        bucket, _, key = path.lstrip("/").partition("/")
        return bucket, key, q

    # ---- verbs
    def do_GET(self):
        body = b""
        if not self.check_auth(body):
            return
        bucket, key, q = self.route()
        if not bucket:
            items = "".join(f"<Bucket><Name>{b}</Name><CreationDate>{iso(os.stat(os.path.join(ROOT, b)).st_mtime)}</CreationDate></Bucket>"
                            for b in sorted(os.listdir(ROOT)))
            return self.reply(200, f"<ListAllMyBucketsResult><Buckets>{items}</Buckets></ListAllMyBucketsResult>")
        if not os.path.isdir(os.path.join(ROOT, bucket)):
            return self.error(404, "NoSuchBucket", "The specified bucket does not exist")
        if not key:
            return self.list_objects(bucket, q)
        p = obj_path(bucket, key)
        if not os.path.isfile(p):
            return self.error(404, "NoSuchKey", "The specified key does not exist.")
        with open(p, "rb") as f:
            data = f.read()
        self.reply(200, data, "application/octet-stream",
                   {"Last-Modified": formatdate(os.stat(p).st_mtime, usegmt=True), "ETag": f'"{hashlib.md5(data).hexdigest()}"'})

    def do_HEAD(self):
        if not self.check_auth(b""):
            return
        bucket, key, q = self.route()
        p = obj_path(bucket, key)
        if not os.path.isfile(p):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        st = os.stat(p)
        self.send_response(200)
        self.send_header("Content-Length", str(st.st_size))
        self.send_header("Last-Modified", formatdate(st.st_mtime, usegmt=True))
        self.end_headers()

    def list_objects(self, bucket, q):
        prefix = q.get("prefix", [""])[0]
        delim = q.get("delimiter", [""])[0]
        token = q.get("continuation-token", [""])[0]
        maxk = min(int(q.get("max-keys", ["1000"])[0]), int(os.environ.get("FAKE_S3_PAGE", "1000")))
        contents, prefixes = [], []
        for k, size, mtime in keys(bucket):
            if not k.startswith(prefix):
                continue
            rest = k[len(prefix):]
            if delim and delim in rest:
                cp = prefix + rest.split(delim)[0] + delim
                if cp not in prefixes:
                    prefixes.append(cp)
                continue
            contents.append((k, size, mtime))
        entries = [("c", c[0], c) for c in contents] + [("p", p, None) for p in prefixes]
        entries.sort(key=lambda e: e[1])
        if token:
            entries = [e for e in entries if e[1] > token]
        page, more = entries[:maxk], len(entries) > maxk
        xml = "<ListBucketResult>"
        xml += f"<Name>{bucket}</Name><Prefix>{html.escape(prefix)}</Prefix><KeyCount>{len(page)}</KeyCount>"
        xml += f"<IsTruncated>{'true' if more else 'false'}</IsTruncated>"
        if more:
            xml += f"<NextContinuationToken>{html.escape(page[-1][1])}</NextContinuationToken>"
        for kind, name, c in page:
            if kind == "c":
                xml += f"<Contents><Key>{html.escape(name)}</Key><Size>{c[1]}</Size><LastModified>{iso(c[2])}</LastModified></Contents>"
            else:
                xml += f"<CommonPrefixes><Prefix>{html.escape(name)}</Prefix></CommonPrefixes>"
        xml += "</ListBucketResult>"
        self.reply(200, xml)

    def do_PUT(self):
        body = self.read_body()
        if not self.check_auth(body):
            return
        bucket, key, q = self.route()
        if not key:
            d = os.path.join(ROOT, bucket)
            if os.path.isdir(d):
                return self.error(409, "BucketAlreadyOwnedByYou", "Your previous request to create the named bucket succeeded and you already own it.")
            os.makedirs(d)
            return self.reply(200)
        if not os.path.isdir(os.path.join(ROOT, bucket)):
            return self.error(404, "NoSuchBucket", "The specified bucket does not exist")
        if "uploadId" in q:
            UPLOADS[q["uploadId"][0]][int(q["partNumber"][0])] = body
            return self.reply(200, headers={"ETag": f'"{hashlib.md5(body).hexdigest()}"'})
        src = self.headers.get("x-amz-copy-source")
        if src:
            sb, _, sk = urllib.parse.unquote(src).lstrip("/").partition("/")
            sp = obj_path(sb, sk)
            if not os.path.isfile(sp):
                return self.error(404, "NoSuchKey", "The specified key does not exist.")
            shutil.copyfile(sp, obj_path(bucket, key))
            return self.reply(200, f"<CopyObjectResult><LastModified>{iso(os.stat(sp).st_mtime)}</LastModified></CopyObjectResult>")
        with open(obj_path(bucket, key), "wb") as f:
            f.write(body)
        self.reply(200, headers={"ETag": f'"{hashlib.md5(body).hexdigest()}"'})

    def do_POST(self):
        body = self.read_body()
        if not self.check_auth(body):
            return
        bucket, key, q = self.route()
        if "uploads" in q:
            uid = uuid.uuid4().hex
            UPLOADS[uid] = {}
            return self.reply(200, f"<InitiateMultipartUploadResult><Bucket>{bucket}</Bucket><Key>{html.escape(key)}</Key><UploadId>{uid}</UploadId></InitiateMultipartUploadResult>")
        if "uploadId" in q:
            parts = UPLOADS.pop(q["uploadId"][0])
            with open(obj_path(bucket, key), "wb") as f:
                for n in sorted(parts):
                    f.write(parts[n])
            return self.reply(200, f"<CompleteMultipartUploadResult><Key>{html.escape(key)}</Key></CompleteMultipartUploadResult>")
        if "delete" in q:
            import xml.etree.ElementTree as ET
            if not self.headers.get("Content-MD5"):
                return self.error(400, "InvalidRequest", "Missing required header for this request: Content-MD5")
            root = ET.fromstring(body)
            for k in root.iter("Key"):
                p = obj_path(bucket, k.text or "")
                if os.path.isfile(p):
                    os.remove(p)
            return self.reply(200, "<DeleteResult></DeleteResult>")
        self.error(400, "InvalidRequest", "unsupported POST")

    def do_DELETE(self):
        if not self.check_auth(b""):
            return
        bucket, key, q = self.route()
        if "uploadId" in q:
            UPLOADS.pop(q["uploadId"][0], None)
            return self.reply(204)
        if not key:
            d = os.path.join(ROOT, bucket)
            if os.listdir(d):
                return self.error(409, "BucketNotEmpty", "The bucket you tried to delete is not empty")
            os.rmdir(d)
            return self.reply(204)
        p = obj_path(bucket, key)
        if os.path.isfile(p):
            os.remove(p)
        self.reply(204)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    print(f"fake S3 on http://127.0.0.1:{PORT}  data: {ROOT}  signature checks: {'on' if botocore else 'OFF'}", flush=True)
    Server(("127.0.0.1", PORT), H).serve_forever()
