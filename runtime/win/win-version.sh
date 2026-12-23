# Sourced by build-win.sh and x64/build-x64.sh: the version details win-manifest.rc puts in the program (Explorer's
# Details tab, Task Manager and the firewall's questions show them).
#   win_version_header <folder> <app name> <version> <file name>
# writes <folder>/win-version.h, and leaves an unchanged one alone so the resource is not compiled again.
win_version_header() {
    _nums="$(echo "$3" | sed 's/[^0-9.].*$//' | awk -F. '{ printf "%d,%d,%d,%d", $1, $2, $3, $4 }')"
    {
        echo "#define WIN_VERSION_NUMBERS $_nums"
        echo "#define WIN_VERSION_TEXT \"$3\""
        echo "#define WIN_APP_NAME \"$2\""
        echo "#define WIN_FILE_NAME \"$4\""
    } > "$1/win-version.h.new"
    if cmp -s "$1/win-version.h.new" "$1/win-version.h"; then
        rm -f "$1/win-version.h.new"
    else
        mv -f "$1/win-version.h.new" "$1/win-version.h"
    fi
}
