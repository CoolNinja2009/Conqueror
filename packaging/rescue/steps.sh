#!/bin/sh
# steps.sh <Containerfile>: writes its RUN, ENV and COPY steps as one shell script, with the build folder in /ctx. It knows only
# the forms that Containerfile.root uses, and it stops at another one.
awk '
    cont { print; cont = /\\$/; next }
    /^(#|ARG |FROM |$)/ { next }
    /^ENV / { sub(/^ENV /, "export "); print; next }
    /^RUN / { sub(/^RUN /, ""); print; cont = /\\$/; next }
    /^COPY [^ ]+ [^ ]+$/ { if ($2 ~ /\/$/) print "cp -a /ctx/" $2 ". " $3; else print "cp /ctx/" $2 " " $3; next }
    { print "steps.sh does not know this line: " $0 > "/dev/stderr"; exit 1 }
' "$1"
