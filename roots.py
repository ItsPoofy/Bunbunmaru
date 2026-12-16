"""Export Mozilla trust anchors for the GitHub download endpoints."""
from pathlib import Path
import ssl
import sys
import certifi

trust = ssl.create_default_context(cafile=certifi.where())
with Path(sys.argv[1]).open("w", encoding="ascii") as output:
    output.write('static const char anchors[] = R"PEM(')
    for cert, der in zip(trust.get_ca_certs(), trust.get_ca_certs(binary_form=True)):
        subject = dict(field for group in cert["subject"] for field in group)
        if subject.get("commonName", "").startswith(("DigiCert", "USERTrust", "ISRG Root", "Sectigo", "Microsoft RSA Root", "GlobalSign")):
            output.write(ssl.DER_cert_to_PEM_cert(der))
    output.write(')PEM";\n')
