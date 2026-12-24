#!/bin/sh
# steps.sh <Containerfile>: writes its RUN, ENV and COPY steps as one shell script, with the build folder in /ctx. It knows only
# the forms that Containerfile.root uses, and it stops at another one. Each RUN step is in its own subshell: "sh -e" then stops
# when a step fails, also when a command in the middle of an "&&" list fails.
awk '
    cont { print; cont = /\\$/; if (!cont) print ")"; next }
    /^(#|ARG |FROM |$)/ { next }
    /^ENV / { sub(/^ENV /, "export "); print; next }
    /^RUN / { sub(/^RUN /, ""); print "("; print; cont = /\\$/; if (!cont) print ")"; next }
    /^COPY [^ ]+ [^ ]+$/ { if ($2 ~ /\/$/) print "cp -a /ctx/" $2 ". " $3; else print "cp /ctx/" $2 " " $3; next }
    { print "steps.sh does not know this line: " $0 > "/dev/stderr"; exit 1 }
' "$1"
