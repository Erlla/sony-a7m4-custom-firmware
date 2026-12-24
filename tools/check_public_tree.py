"""Check the Git publication set, including the two intentionally public keys."""
import hashlib
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PUBLIC_KEYS = {"keys/published/A7M4_updater_private.pem", "keys/published/A7M4_updater_public.pem"}
PUBLIC_BOOT = {
    "fastboot/assets/fastboot.bin": "330ac322bd0e40a7bb4974f69a2667e7d59a25e59c1322339690f30a3ceadbdc",
    "fastboot/assets/uart_boot.ino.uf2": "c004d752536981aee731a5211dc4b631959a3f98f5c9a0426e89c4791aad2fb1",
}
WORKER = "no-fastboot-install/software/app/rpc_worker/libJit_template.so"
BLOCKED = {".bin", ".img", ".uf2", ".dat", ".exe", ".dll", ".cat", ".pfx", ".p12", ".zip", ".7z", ".tar", ".so", ".key"}

CODE_SPAN = re.compile(r"(?<!`)(`+)(?!`)[^\n]+?(?<!`)\1(?!`)")


def local_links(text):
    """Local Markdown link targets without anchors; code such as `vt[0](0x0690)` is not a link."""
    links = re.findall(r"\]\(([^\s)]+)\)", CODE_SPAN.sub("", text))
    return [link.split("#")[0] for link in links if "://" not in link and not link.startswith("#")]


def published_binaries():
    """Binaries that belong in Git, with their hash; build_worker.py records the worker's in its manifest."""
    worker = json.loads((ROOT / WORKER).with_name("worker_manifest.json").read_text("utf-8"))
    return {**PUBLIC_BOOT, WORKER: worker["template"]["sha256"]}


def check():
    raw = subprocess.check_output(["git", "-C", str(ROOT), "ls-files", "--cached", "--others", "--exclude-standard", "-z"])
    paths = sorted(set(p.decode("utf-8") for p in raw.split(b"\0") if p))
    errors = []
    sound_manifest = ROOT / "native/custom-sounds/source-manifest.json"
    if sound_manifest.exists():
        for row in json.loads(sound_manifest.read_text("utf-8"))["files"]:
            if row["path"] not in paths:
                errors.append("Native sound source missing from publication set: " + row["path"])
    manifest = json.loads((ROOT / "keys/published/fingerprints.json").read_text("utf-8"))
    binaries = published_binaries()
    for relative in paths:
        path = ROOT / relative
        if not path.is_file():
            errors.append(f"Missing publication file: {relative}")
            continue
        data = path.read_bytes()
        if relative in binaries:
            if hashlib.sha256(data).hexdigest() != binaries[relative]:
                errors.append(f"Published binary changed: {relative}")
            continue
        if path.is_symlink() or getattr(path, "is_junction", lambda: False)():
            errors.append(f"Linked publication file: {relative}")
        if path.suffix.lower() in BLOCKED or "sessions" in path.parts or relative.startswith(("vendor/local/", "local/", "runtime/", "backups/", "output/")):
            errors.append(f"Local/proprietary artifact in publication: {relative}")
        if relative in PUBLIC_KEYS:
            expected = manifest["files"][path.name]
            if hashlib.sha256(data).hexdigest() != expected:
                errors.append(f"Published key changed: {relative}")
            continue
        if path.suffix.lower() == ".pem" or re.search(rb"-----BEGIN (?:RSA |EC |ENCRYPTED |OPENSSH )?PRIVATE KEY-----", data):
            errors.append(f"Unexpected key material: {relative}")
        if path.suffix.lower() in (".py", ".md", ".json", ".toml", ".bat", ".cmd"):
            try:
                text = data.decode("utf-8")
            except UnicodeError:
                errors.append(f"Not UTF-8: {relative}")
                continue
            if "\ufffd" in text:
                errors.append(f"Replacement character: {relative}")
            if ("G:" + "/AIwork/") in text or ("G:" + "\\AIwork\\") in text:
                errors.append(f"Private workspace path: {relative}")
            if path.suffix.lower() == ".md":
                for link in local_links(text):
                    target = (path.parent / link).resolve()
                    if not target.is_relative_to(ROOT) or not target.exists():
                        errors.append(f"Broken local link in {relative}: {link}")
    from cryptography.hazmat.primitives import serialization, hashes
    from cryptography.hazmat.primitives.asymmetric import padding
    private = serialization.load_pem_private_key((ROOT / "keys/published/A7M4_updater_private.pem").read_bytes(), None)
    public = serialization.load_pem_public_key((ROOT / "keys/published/A7M4_updater_public.pem").read_bytes())
    if private.public_key().public_numbers() != public.public_numbers():
        errors.append("Published key pair does not match")
    der = public.public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
    if hashlib.sha256(der).hexdigest() != "eed3fd52e3adc60ef13b584bc0b50345ee96639be81efa02e0031a6eccc65e76":
        errors.append("Wrong published signing identity")
    challenge = b"a7m4-public-research-key-pair-check"
    signature = private.sign(challenge, padding.PKCS1v15(), hashes.SHA256())
    public.verify(signature, challenge, padding.PKCS1v15(), hashes.SHA256())
    if not PUBLIC_KEYS.issubset(paths):
        errors.append("The explicitly published pair must be included in Git")
    return {"files_checked": len(paths), "published_key_pair_verified": True, "errors": errors}


if __name__ == "__main__":
    result = check()
    print(json.dumps(result, ensure_ascii=False, indent=2))
    raise SystemExit(bool(result["errors"]))
