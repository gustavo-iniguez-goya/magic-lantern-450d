#!/usr/bin/env python3
# extract module strings from README.md (preferred) or README.rst
#
# Python 3 version.  The original script needed python2 + docutils/rst2html +
# html2text + the RBF font reader just to turn a small RST file into plain
# text.  This version parses the metadata and body directly, so the module
# build has no external Python dependencies.

import sys, re, os, socket, getpass, textwrap
from datetime import datetime, timezone


def c_repr(name):
    if "\n" in name:
        s = "\n"
        for line in name.split("\n"):
            s += '    "%s\\n"\n' % line.replace('"', r'\"')
        return s
    return '"%s"' % name.replace('"', r'\"')


strings = []


def add_string(name, value):
    a = chr(ord('a') + len(strings))
    print("static char __module_string_%s_name [] MODULE_STRINGS_SECTION = %s;" % (a, c_repr(name)))
    print("static char __module_string_%s_value[] MODULE_STRINGS_SECTION = %s;" % (a, c_repr(value)))
    strings.append((name, value))


def declare_string_section():
    print()
    print("MODULE_STRINGS_START()")
    for i in range(len(strings)):
        a = chr(ord('a') + i)
        print("    MODULE_STRING(__module_string_%s_name, __module_string_%s_value)" % (a, a))
    print("MODULE_STRINGS_END()")


def wrap_paragraphs(text):
    """Normalise whitespace and wrap each paragraph to a readable width."""
    out = []
    for para in re.split(r"\n\s*\n", text):
        para = " ".join(para.split())
        if not para:
            continue
        out.append(textwrap.fill(para, width=60))
    return "\n\n".join(out).strip()


def main():
    readme = "README.md" if os.path.exists("README.md") else "README.rst"
    with open(readme, encoding="utf-8") as f:
        inp = f.read().replace("\r\n", "\n")

    lines = inp.strip("\n").split("\n")
    title = lines[0].strip() if lines else ""

    metadata = []
    body_lines = []
    in_body = False
    for line in lines[2:]:
        stripped = line.strip()
        m = re.match(r"^:([^:]+):(.+)$", stripped)
        if m:
            name, value = m.group(1).strip(), m.group(2).strip()
            # placeholders such as <your name here> are not real metadata
            if not (value.startswith("<") and value.endswith(">")):
                metadata.append((name, value))
            continue
        if stripped.startswith(".."):
            continue
        if stripped or in_body:
            in_body = True
            body_lines.append(line)

    add_string("Name", title)

    tags = {}
    for name, value in metadata:
        add_string(name, value)
        tags[name] = value

    if "Author" not in tags and "Authors" not in tags:
        print("Warning: 'Author/Authors' tag is missing.", file=sys.stderr)
    if "License" not in tags:
        print("Warning: 'License' tag is missing.", file=sys.stderr)
    if "Summary" not in tags:
        print("Warning: 'Summary' tag is missing.", file=sys.stderr)

    # Split the body into a Description block and one block per "# " section.
    desc_lines = []
    sections = []
    current = None
    for line in body_lines:
        if line.startswith("# "):
            if current is not None:
                sections.append(current)
            current = [line[2:].strip()]
        elif current is not None:
            current.append(line)
        else:
            desc_lines.append(line)
    if current is not None:
        sections.append(current)

    desc = wrap_paragraphs("\n".join(desc_lines))
    if not desc:
        desc = tags.get("Summary", "")
    add_string("Description", desc)

    page = 0
    for section in sections:
        heading = section[0]
        text = wrap_paragraphs("\n".join(section[1:]))
        page += 1
        value = text if text else heading
        add_string("Help page %d" % page, value)

    build_date = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")
    try:
        build_user = getpass.getuser() + "@" + socket.gethostname()
    except Exception:
        build_user = "unknown"

    add_string("Build date", build_date)
    add_string("Build user", build_user)

    declare_string_section()


if __name__ == "__main__":
    main()
