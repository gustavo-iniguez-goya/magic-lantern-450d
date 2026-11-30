# print the module_strings section from a ML module (*.mo)
# Python 3 version.
import sys
from struct import unpack


def getLongLE(d, a):
    return unpack('<L', d[a:a + 4])[0]


def getString(d, a):
    return d[a:d.index(b'\0', a)]


strings = open(sys.argv[1], "rb").read()

# iterate through all module strings
a = 0
while getLongLE(strings, a):
    key = getString(strings, getLongLE(strings, a)).decode("utf-8", "replace")
    val = getString(strings, getLongLE(strings, a + 4)).decode("utf-8", "replace").strip("\n")
    # display max 3 lines, indented to match the other strings
    val = "\n              ".join(val.split("\n")[0:3]) \
        + (" [...]" if val.count("\n") > 3 else "")
    print("%-12s: %s" % (key, val))
    a += 8
