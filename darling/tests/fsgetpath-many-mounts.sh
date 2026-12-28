#!/bin/sh
# Starts a container on a system with many mounts, as a containerized desktop has
# (Distrobox shows about 200). dyld calls fsgetpath() for every program it
# starts, so a failure there keeps launchd from starting.
#
# Run as root in a mount namespace of its own, with a shut down prefix:
#   sudo unshare -m sh fsgetpath-many-mounts.sh <user> <prefix> <darling> [mounts]
set -eu
user=$1 prefix=$2 darling=$3 count=${4:-200}
dir=$(mktemp -d)
chmod 755 "$dir"

i=0
while [ "$i" -lt "$count" ]; do
	mkdir "$dir/$i"
	mount -t tmpfs -o size=64k many-mounts "$dir/$i"
	i=$((i + 1))
done

guest() {
	sudo -u "$user" env DPREFIX="$prefix" "$darling" "$@" </dev/null
}

status=0
if guest shell /bin/echo started; then
	echo "PASS: the container starts with $(wc -l < /proc/self/mountinfo) mounts"
else
	echo "FAIL: the container did not start with $(wc -l < /proc/self/mountinfo) mounts"
	status=1
fi
guest shutdown || true

# the mounts go away with the namespace; the empty directories do not
i=0
while [ "$i" -lt "$count" ]; do
	umount "$dir/$i"
	rmdir "$dir/$i"
	i=$((i + 1))
done
rmdir "$dir"
exit $status
