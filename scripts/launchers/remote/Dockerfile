# RAV-60 launcher test matrix: one distro's real launcher packages plus a headless desktop (Sway
# with the headless backend, Xvfb for X11 Rofi). Built on the throwaway test VM by setup.sh;
# Ravel itself is not installed here: its Nix closure is bind-mounted read-only from the VM.
ARG BASE
FROM ${BASE}
ARG DISTRO
ARG UID=1000
ARG GID=1000
COPY install-packages.sh /install-packages.sh
RUN sh /install-packages.sh "$DISTRO"
# The test user gets the VM user's uid/gid so the bind-mounted palette socket and output dirs work.
# A base image's own uid-$UID user (ubuntu:24.04 has "ubuntu") goes first, with its group.
RUN (getent passwd "$UID" | cut -d: -f1 | xargs -r userdel -r 2>/dev/null || true) \
 && (getent group "$GID" >/dev/null || groupadd -g "$GID" ravel) \
 && useradd -m -u "$UID" -g "$GID" -s /bin/bash ravel \
 && mkdir -p /home/ravel/.config /home/ravel/.local/share "/run/user/$UID" /shim \
 && chown -R "$UID:$GID" /home/ravel "/run/user/$UID" /shim && chmod 700 "/run/user/$UID"
