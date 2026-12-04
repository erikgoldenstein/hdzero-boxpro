#!/bin/sh

# Avoid unnecessary `ls` subshell forks when directories are empty.
if [ ! -f /mnt/app/services/scripts/install/install.done ]; then
	for FILE in /mnt/app/services/scripts/install/*; do
		[ -x "$FILE" ] || continue
		echo "Installing service: $(basename "$FILE")"
		"$FILE" &
	done
	touch /mnt/app/services/scripts/install/install.done
fi

for FILE in /mnt/app/services/scripts/runtime/*; do
	[ -x "$FILE" ] || continue
	echo "Starting service: $(basename "$FILE")"
	"$FILE" &
done
