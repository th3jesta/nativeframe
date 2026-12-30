#!/usr/bin/env python3
"""Package a webOS web app + optional companion JS service into an .ipk archive."""
import io, json, os, subprocess, sys, tarfile, tempfile

def add_tree(tf, src_dir, arc_base):
    total = 0
    for root, dirs, files in os.walk(src_dir):
        dirs.sort()
        files.sort()
        rel = os.path.relpath(root, src_dir)
        arc_dir = arc_base + ("" if rel == "." else "/" + rel)
        ti = tarfile.TarInfo(arc_dir)
        ti.type = tarfile.DIRTYPE
        ti.mode = 0o755
        tf.addfile(ti)
        for fn in files:
            full = os.path.join(root, fn)
            st = os.stat(full)
            total += st.st_size
            ti = tf.gettarinfo(full, arcname=f"{arc_dir}/{fn}")
            ti.uid = ti.gid = 0
            ti.uname = ti.gname = "root"
            with open(full, "rb") as fp:
                tf.addfile(ti, fp)
    return total

def write_ipk(out_ipk, members):
    # Common ar format: older webOS (e.g. webOS 6) rejects GNU ar's trailing-slash names.
    with open(out_ipk, "wb") as out:
        out.write(b"!<arch>\n")
        for name, body in members:
            fields = [
                name.ljust(16), "0".ljust(12), "0".ljust(6), "0".ljust(6),
                "100644".ljust(8), str(len(body)).ljust(10),
            ]
            out.write(("".join(fields) + chr(96) + "\n").encode("ascii"))
            out.write(body)
            if len(body) % 2:
                out.write(b"\n")

def pack(app_dir, service_dir, out_ipk):
    import shutil
    shared = os.path.join(app_dir, "scaling.js")
    if os.path.isfile(shared):
        ss = os.path.join(app_dir, "screensaver")
        if os.path.isdir(ss):
            shutil.copyfile(shared, os.path.join(ss, "scaling.js"))
        if service_dir and os.path.isdir(service_dir):
            shutil.copyfile(shared, os.path.join(service_dir, "scaling.js"))

    with open(os.path.join(app_dir, "appinfo.json")) as f:
        info = json.load(f)
    app_id = info["id"]
    version = info.get("version", "0.1.0")
    arch = info.get("arch", "all")

    svc_id = None
    if service_dir and os.path.isdir(service_dir):
        with open(os.path.join(service_dir, "services.json")) as f:
            svc_id = json.load(f)["id"]

    os.makedirs(os.path.dirname(os.path.abspath(out_ipk)), exist_ok=True)

    with tempfile.TemporaryDirectory() as td:
        db = os.path.join(td, "debian-binary")
        with open(db, "wb") as f:
            f.write(b"2.0\n")

        data_tgz = os.path.join(td, "data.tar.gz")
        total = 0
        with tarfile.open(data_tgz, "w:gz", format=tarfile.GNU_FORMAT) as tf:
            for d in ("./usr", "./usr/palm", "./usr/palm/applications"):
                ti = tarfile.TarInfo(d); ti.type = tarfile.DIRTYPE; ti.mode = 0o755; tf.addfile(ti)
            total += add_tree(tf, app_dir, f"./usr/palm/applications/{app_id}")
            if svc_id:
                ti = tarfile.TarInfo("./usr/palm/services"); ti.type = tarfile.DIRTYPE; ti.mode = 0o755; tf.addfile(ti)
                total += add_tree(tf, service_dir, f"./usr/palm/services/{svc_id}")
            for d in ("./usr/palm/packages", f"./usr/palm/packages/{app_id}"):
                ti = tarfile.TarInfo(d); ti.type = tarfile.DIRTYPE; ti.mode = 0o755; tf.addfile(ti)
            pkg = {"id": app_id, "version": version, "app": app_id}
            if svc_id:
                pkg["services"] = [svc_id]
            pkg_bytes = (json.dumps(pkg, indent=2) + "\n").encode("utf-8")
            ti = tarfile.TarInfo(f"./usr/palm/packages/{app_id}/packageinfo.json")
            ti.size = len(pkg_bytes); ti.mode = 0o644; ti.uid = ti.gid = 0; ti.uname = ti.gname = "root"
            tf.addfile(ti, io.BytesIO(pkg_bytes))
            total += len(pkg_bytes)

        control_txt = (
            f"Package: {app_id}\n"
            f"Version: {version}\n"
            f"Section: misc\n"
            f"Priority: optional\n"
            f"Architecture: {arch}\n"
            f"Installed-Size: {max(1, total)}\n"
            f"Maintainer: {info.get('vendor', 'Sky Meadow Software')}\n"
            f"Description: {info.get('title', app_id)}\n"
            f"webOS-Package-Format-Version: 2\n"
            f"webOS-Packager-Version: 1.0.0\n"
        ).encode()
        ctrl_tgz = os.path.join(td, "control.tar.gz")
        with tarfile.open(ctrl_tgz, "w:gz", format=tarfile.GNU_FORMAT) as tf:
            ti = tarfile.TarInfo("./control")
            ti.size = len(control_txt)
            ti.mode = 0o644
            tf.addfile(ti, io.BytesIO(control_txt))

        if os.path.exists(out_ipk):
            os.remove(out_ipk)
        members = []
        for member in (db, ctrl_tgz, data_tgz):
            with open(member, "rb") as fp:
                members.append((os.path.basename(member), fp.read()))
        write_ipk(out_ipk, members)
    print(f"Packed {out_ipk} ({os.path.getsize(out_ipk)} bytes)")

if __name__ == "__main__":
    if len(sys.argv) == 3:
        pack(sys.argv[1], None, sys.argv[2])
    else:
        pack(sys.argv[1], sys.argv[2], sys.argv[3])
