"""gen_link_certs.py — make the certificates the TLS control link needs.

    python3 dashboard/tools/gen_link_certs.py --out ~/.ego-link --device-id ego-one-01

Creates, in --out (never in the repository):

    ca.pem            the CA both ends trust
    host.pem, host-key.pem        the bridge's certificate (SAN: localhost, 127.0.0.1, this host)
    device.pem, device-key.pem    the robot's certificate (CN: the device id)

and prints a `secrets.h` fragment with the CA, the client certificate and the
client key as C string literals, ready to paste into
`firmware/EGO_One_Alpha_v0_9_0/secrets.h` (which is git-ignored).

Why a private CA instead of a public one: the device has to trust exactly one
bridge, not "any certificate a public CA would issue for a name". Pinning our own
CA means a stolen public certificate cannot impersonate the host, and the client
certificate means the host knows which robot connected.

The device certificate's private key sits in the device's flash. That is only
acceptable once flash encryption is on (docs/production-hardening.md); on a
stock build, treat a stolen robot as a stolen client certificate and re-issue it
(delete device.pem, run this script again, reflash secrets.h).

MIT, copyright Mohamed Rabia. Part of M19 Robotics.
"""

from __future__ import annotations

import argparse
import datetime
import os
import socket
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID


def _key():
    return ec.generate_private_key(ec.SECP256R1())


def _name(common_name):
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, common_name)])


def _write_private(path, key):
    data = key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption(),
    )
    with open(path, "wb") as handle:
        handle.write(data)
    os.chmod(path, 0o600)


def _write_cert(path, cert):
    with open(path, "wb") as handle:
        handle.write(cert.public_bytes(serialization.Encoding.PEM))
    os.chmod(path, 0o644)


def make_ca(now, days=3650):
    key = _key()
    subject = _name("EGO One link CA")
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now)
        .not_valid_after(now + datetime.timedelta(days=days))
        .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
        .add_extension(
            x509.KeyUsage(
                digital_signature=True, content_commitment=False, key_encipherment=False,
                data_encipherment=False, key_agreement=False, key_cert_sign=True,
                crl_sign=True, encipher_only=False, decipher_only=False,
            ),
            critical=True,
        )
        .sign(key, hashes.SHA256())
    )
    return key, cert


def make_host_cert(ca_key, ca_cert, now, hostname, days=825):
    key = _key()
    san = [x509.DNSName("localhost"), x509.IPAddress(__import__("ipaddress").ip_address("127.0.0.1"))]
    if hostname and hostname not in ("localhost",):
        try:
            san.append(x509.IPAddress(__import__("ipaddress").ip_address(hostname)))
        except ValueError:
            san.append(x509.DNSName(hostname))
    cert = (
        x509.CertificateBuilder()
        .subject_name(_name("ego-one-bridge"))
        .issuer_name(ca_cert.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now)
        .not_valid_after(now + datetime.timedelta(days=days))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(x509.SubjectAlternativeName(san), critical=False)
        .add_extension(
            x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]),
            critical=False,
        )
        .sign(ca_key, hashes.SHA256())
    )
    return key, cert


def make_device_cert(ca_key, ca_cert, now, device_id, days=1825):
    key = _key()
    cert = (
        x509.CertificateBuilder()
        .subject_name(_name(device_id))
        .issuer_name(ca_cert.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now)
        .not_valid_after(now + datetime.timedelta(days=days))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(
            x509.ExtendedKeyUsage([x509.ExtendedKeyUsageOID.CLIENT_AUTH]),
            critical=False,
        )
        .sign(ca_key, hashes.SHA256())
    )
    return key, cert


def c_literal(pem_bytes):
    """A PEM file as a C string literal, one line per source line."""
    text = pem_bytes.decode("ascii").strip().splitlines()
    return "\n".join('    "%s\\n"' % line for line in text)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default=os.path.expanduser("~/.ego-link"),
                        help="directory for the PEM files (default ~/.ego-link)")
    parser.add_argument("--device-id", default="ego-one-01",
                        help="common name of the robot's certificate")
    parser.add_argument("--hostname", default=socket.gethostname(),
                        help="extra name the bridge's certificate is valid for")
    parser.add_argument("--force", action="store_true",
                        help="overwrite existing files")
    args = parser.parse_args(argv)

    out = os.path.abspath(os.path.expanduser(args.out))
    if os.path.exists(out) and not args.force and any(
        name.endswith(".pem") for name in os.listdir(out)
    ):
        raise SystemExit(f"{out} already has certificates; pass --force to replace them")
    os.makedirs(out, exist_ok=True)
    os.chmod(out, 0o700)

    now = datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(minutes=5)
    ca_key, ca_cert = make_ca(now)
    host_key, host_cert = make_host_cert(ca_key, ca_cert, now, args.hostname)
    device_key, device_cert = make_device_cert(ca_key, ca_cert, now, args.device_id)

    _write_private(os.path.join(out, "ca-key.pem"), ca_key)
    _write_cert(os.path.join(out, "ca.pem"), ca_cert)
    _write_private(os.path.join(out, "host-key.pem"), host_key)
    _write_cert(os.path.join(out, "host.pem"), host_cert)
    _write_private(os.path.join(out, "device-key.pem"), device_key)
    _write_cert(os.path.join(out, "device.pem"), device_cert)

    ca_pem = ca_cert.public_bytes(serialization.Encoding.PEM)
    device_pem = device_cert.public_bytes(serialization.Encoding.PEM)
    device_key_pem = device_key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption(),
    )

    print(f"certificates written to {out}")
    print(f"  CA      {ca_cert.subject.rfc4514_string()}  "
          f"sha256 {ca_cert.fingerprint(hashes.SHA256()).hex()}")
    print(f"  host    {host_cert.subject.rfc4514_string()}  "
          f"sha256 {host_cert.fingerprint(hashes.SHA256()).hex()}")
    print(f"  device  {device_cert.subject.rfc4514_string()}  "
          f"sha256 {device_cert.fingerprint(hashes.SHA256()).hex()}")
    print()
    print("Paste this into firmware/EGO_One_Alpha_v0_9_0/secrets.h (git-ignored):")
    print()
    print("#define EGO_LINK_ENABLED 1")
    print("#define EGO_LINK_HOST \"%s\"" % (args.hostname or "localhost"))
    print("#define EGO_LINK_PORT 4243")
    print("static const char EGO_LINK_ROOT_CA[] =")
    print(c_literal(ca_pem) + ";")
    print("static const char EGO_LINK_CLIENT_CERT[] =")
    print(c_literal(device_pem) + ";")
    print("static const char EGO_LINK_CLIENT_KEY[] =")
    print(c_literal(device_key_pem) + ";")
    print()
    print("The bridge side uses:")
    print(f"  --link-ca {out}/ca.pem --link-cert {out}/host.pem --link-key {out}/host-key.pem")
    return 0


if __name__ == "__main__":
    sys.exit(main())
