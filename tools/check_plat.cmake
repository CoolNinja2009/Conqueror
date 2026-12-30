# check_plat.cmake: fails when a source file outside src/plat/ can call Win32, COM or Shell APIs.
#
#   cmake -DSRC=<repo>/src -P tools/check_plat.cmake
#
# The build runs it (the check_plat target). A file outside src/plat/ may include only:
#   - the C standard headers and the compiler headers in `allowed` below, with angle brackets;
#   - project and third-party headers with quotes, except a Windows SDK header by name.
# Code outside src/plat/ also compiles with "implicit function declaration" as an error (CMakeLists.txt), so a
# call to a Windows function without its header fails too. Together, the two rules keep all Windows calls in
# src/plat/. To add a Windows call, add it to a subsystem of the platform layer (src/plat/<subsystem>.h and
# src/plat/win/<subsystem>.c).
#
# Two more rules keep the code outside src/plat/ correct on Linux:
#   - A fixed backslash character ('\\') is not a separator there. Use PLAT_SEP, PLAT_SEPC or plat_is_sep. Text that is no
#     path (JSON, regular expressions, command lines) needs it: `slashes` below has the number of such lines of each file.
#   - "%s" in a wide print call is a wide string on Windows and a narrow one on Linux. Use "%ls" or "%hs".

cmake_minimum_required(VERSION 3.24)
if(NOT SRC)
    message(FATAL_ERROR "check_plat: give -DSRC=<repo>/src")
endif()
get_filename_component(SRC "${SRC}" ABSOLUTE)

set(allowed
    assert.h ctype.h errno.h float.h inttypes.h iso646.h limits.h locale.h math.h setjmp.h signal.h stdalign.h
    stdarg.h stdatomic.h stdbool.h stddef.h stdint.h stdio.h stdlib.h stdnoreturn.h string.h tgmath.h threads.h
    time.h uchar.h wchar.h wctype.h
    # C++ standard headers (no extension) are allowed by the rule below
    emmintrin.h intrin.h malloc.h search.h)

# Windows SDK headers that are wrong in quotes too.
set(windows_headers
    windows.h winbase.h winuser.h winnt.h windef.h wingdi.h winreg.h winioctl.h winerror.h winnls.h winver.h
    winsvc.h winternl.h winsock2.h ws2tcpip.h wininet.h winhttp.h winevt.h winstring.h
    shlobj.h shlobj_core.h shellapi.h shlwapi.h shobjidl.h shobjidl_core.h shtypes.h shlguid.h shellscalingapi.h
    objbase.h ole2.h oleidl.h objidl.h oleauto.h olectl.h unknwn.h combaseapi.h objbase.h propvarutil.h propkey.h
    propsys.h propidl.h structuredquery.h knownfolders.h initguid.h
    commctrl.h commoncontrols.h commdlg.h dwmapi.h uxtheme.h wincodec.h thumbcache.h richedit.h
    bcrypt.h wincrypt.h ncrypt.h sddl.h aclapi.h accctrl.h securitybaseapi.h
    cfapi.h tlhelp32.h psapi.h processthreadsapi.h synchapi.h fileapi.h handleapi.h errhandlingapi.h
    libloaderapi.h memoryapi.h sysinfoapi.h ioapiset.h namedpipeapi.h jobapi.h jobapi2.h heapapi.h
    mmsystem.h mmdeviceapi.h versionhelpers.h ntstatus.h intsafe.h strsafe.h pathcch.h
    uiautomation.h uiautomationclient.h uiautomationcore.h oleacc.h
    d3d11.h d3d12.h dxgi.h dxgi1_6.h d2d1.h dwrite.h mfapi.h mfidl.h
    process.h io.h direct.h conio.h)

# The lines with a fixed backslash that were read and are correct. Change a number only when the new line is no path.
# (A line with a square bracket can join others in a list of CMake: query.c shows 2 for its 5.)
set(slashes
    addr.c=1
    arc/engine.c=1
    arc/journal.c=1
    dirsize.c=3
    doc_text.c=1
    ed/edsearch.c=1
    copy_jobs.c=1
    disks_doc.c=1
    disks_hist.c=2
    elevate.c=3
    clean.c=1
    ed/edconfig.c=5
    ed/edlsp.c=2
    ed/edlsp_read.c=2
    ed/edmd.c=6
    fs.c=1
    games.c=4
    games_scan.c=2
    rgline.c=2
    goz.c=2
    json.c=4
    pickmsg.c=1
    play/plist.c=4
    tagwrite.c=3
    play/vis_feed.c=2
    player.c=5
    query.c=2
    remote.c=1
    rpath.c=1
    sizes.c=1
    term.c=3
    theme.c=1
    treecache.c=2
    ui_dnd.c=2
    ui_net.c=1
    ui_copies.c=1
    ui_disks_tools.c=1
    ui_rules.c=3
    ui_term.c=2
    util.c=7
    vedit/graph.c=2
    vedit/journal.c=2
    vedit/parse.c=1
    vedit/plan.c=3)

file(GLOB_RECURSE files "${SRC}/*.c" "${SRC}/*.h" "${SRC}/*.cpp" "${SRC}/*.hpp")
set(bad "")
set(marks "")
foreach(f ${files})
    file(RELATIVE_PATH rel "${SRC}" "${f}")
    string(REPLACE "\\" "/" rel "${rel}")
    if(rel MATCHES "^plat/")
        continue()
    endif()
    file(STRINGS "${f}" lines REGEX "'\\\\\\\\'")
    list(LENGTH lines n)
    if(n GREATER 0 AND NOT "${rel}=${n}" IN_LIST slashes)
        string(APPEND marks "\n  src/${rel}: ${n} line(s) with a fixed backslash character")
    endif()
    file(STRINGS "${f}" lines REGEX "(printf|printf_s)[ ]*\\(.*L\"[^\"]*%[-0-9.*]*s")
    list(LENGTH lines n)
    if(n GREATER 0)
        string(APPEND marks "\n  src/${rel}: ${n} wide print call(s) with %s")
    endif()
    file(STRINGS "${f}" lines REGEX "^[ \t]*#[ \t]*include")
    foreach(line IN LISTS lines)
        if(line MATCHES "#[ \t]*include[ \t]*<([^>]+)>")
            set(h "${CMAKE_MATCH_1}")
            string(TOLOWER "${h}" hl)
            if(NOT hl IN_LIST allowed AND hl MATCHES "\\.")
                list(APPEND bad "src/${rel}: <${h}>")
            elseif(hl IN_LIST windows_headers)
                list(APPEND bad "src/${rel}: <${h}>")
            endif()
        elseif(line MATCHES "#[ \t]*include[ \t]*\"([^\"]+)\"")
            get_filename_component(name "${CMAKE_MATCH_1}" NAME)
            string(TOLOWER "${name}" nl)
            if(nl IN_LIST windows_headers OR CMAKE_MATCH_1 MATCHES "(^|/)plat/win/")
                list(APPEND bad "src/${rel}: \"${CMAKE_MATCH_1}\"")
            endif()
        endif()
    endforeach()
endforeach()

if(bad)
    list(LENGTH bad n)
    string(REPLACE ";" "\n  " text "${bad}")
    message(FATAL_ERROR "check_plat: ${n} include(s) outside src/plat/ can reach Win32, COM or Shell APIs. "
                        "Put these calls behind the platform layer (src/plat/):\n  ${text}")
endif()
if(marks)
    message(FATAL_ERROR "check_plat: this code is not correct on Linux (see the top of tools/check_plat.cmake):${marks}")
endif()
message(STATUS "check_plat: no Windows headers outside src/plat/")
