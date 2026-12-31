#!/bin/sh
# run.sh: kyty-gpu-right with the kernel's real capabilities, as root in a container that is thrown away (never on a machine that is used):
#   docker run --rm --cap-add SYS_NICE -v <repository>:/r:ro <an image with cc, c++, libcap and util-linux> sh /r/tools/bc250-gpu-right/test/run.sh
# Its installer with made-up tools: decky-plugin/tests/test_gpu_right.py.
set -u
[ -f /.dockerenv ] || [ "${1:-}" = --really ] || { echo "only in a container"; exit 2; }
bad=0
ok() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: '$2', not '$3'"; bad=1; fi; }
T=/usr/local/bin/kyty-gpu-right
mkdir -p /p && cp /r/tools/bc250-gpu-right/kyty-gpu-right.sh /p/
${CC:-cc} -Wall -Wextra -Werror -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-pie -no-pie -o /p/kyty-gpu-right /r/tools/bc250-gpu-right/kyty-gpu-right.c || exit 1
${CXX:-c++} -std=c++20 -O1 -I /r/src -o /usr/local/bin/right /r/tools/bc250-gpu-right/test/right.cpp || exit 1
groupadd -g 4242 player; G=4242
as() { setpriv --reuid 1234 --regid "$1" --clear-groups --inh-caps=-all sh -c "$2"; } # (a shell: setpriv itself still has root's rights when it starts something)

ok "said once it was seen to work" "$(sh /p/kyty-gpu-right.sh install player)" "kyty-gpu-right installed: $T (group player)"
ok "installed" "$(stat -c %u:%g:%a $T) $(getcap $T | sed 's/.* //')" "0:$G:750 cap_sys_nice=p"
i=$(stat -c %i $T); sh /p/kyty-gpu-right.sh install player; ok "left alone" "$(stat -c %i $T)" "$i"
setcap -r $T; sh /p/kyty-gpu-right.sh install player >/dev/null; ok "the capability comes back" "$(getcap $T | sed 's/.* //')" "cap_sys_nice=p"
rm $T; ln -s /etc/passwd $T; sh /p/kyty-gpu-right.sh install player >/dev/null; ok "a link is not followed" "$(head -c4 /etc/passwd)$(test -L $T || echo ' file')" "root file"
as 1234 "$T /bin/true 2>/dev/null"; ok "other users may not" $? 126

ok "the right alone, and an ordinary program" "$(as "$G" "LD_LIBRARY_PATH=/x $T /usr/local/bin/right start")" "sys_nice secure 0 dumpable 1 /x"
ok "nothing else that was handed on" "$(setpriv --reuid 1234 --regid "$G" --clear-groups --inh-caps=-all,+chown --ambient-caps=+chown sh -c "$T /usr/local/bin/right start")" "sys_nice secure 0 dumpable 1 -"
ok "withheld by the bounding set" "$(setpriv --bounding-set=-sys_nice --reuid 1234 --regid "$G" --clear-groups --inh-caps=-all sh -c "$T /usr/local/bin/right start")" "none secure 0 dumpable 1 -"
ok "no_new_privs" "$(setpriv --no-new-privs --reuid 1234 --regid "$G" --clear-groups --inh-caps=-all sh -c "$T /usr/local/bin/right start")" "none secure 0 dumpable 1 -"
as "$G" "$T true 2>/dev/null"; ok "a full path only" $? 2
as "$G" "$T 2>/dev/null"; ok "no program" $? 2
as "$G" "$T /nope 2>/dev/null"; ok "a program that is not there" $? 127

ok "Kyty's use of it" "$(as "$G" "$T /usr/local/bin/right use")" "others none, children none, in the call sys_nice, after it none, again none, threads that keep it 0"
as "$G" "$T /usr/local/bin/right return"; ok "an end before the device is made" $? 7
as "$G" "$T /usr/local/bin/right exit"; ok "an exit() before it" $? 8
ok "without the starter" "$(as "$G" "/usr/local/bin/right use")" "others none, children none, in the call none, after it none, again none, threads that keep it 0"

setcap -r $T
ok "the right is withheld" "$(setpriv --bounding-set=-sys_nice sh /p/kyty-gpu-right.sh install player | sed 's/.*: //')" "Kyty runs at normal GPU priority"
useradd -M -g player one; useradd -M -g player two
sh /p/kyty-gpu-right.sh install player >/dev/null 2>&1; W="kyty-gpu-right: others are in the group player too"
ok "a group of several: somebody else's is left" "$(sh /p/kyty-gpu-right.sh install player; echo $?)$(ls $T)" "$W: not set up again, but the one that is there works and is left: $T
0$T"
ok "a group of several: the caller's own goes" "$(sh /p/kyty-gpu-right.sh install player $T; echo $?)$(ls $T 2>/dev/null)" "$W: Kyty runs at normal GPU priority
3"
userdel two; sh /p/kyty-gpu-right.sh install player >/dev/null; ok "for one alone" "$(stat -c %a $T)" 750
ok "removed" "$(sh /p/kyty-gpu-right.sh remove)$(ls $T 2>/dev/null)" "kyty-gpu-right removed: $T"
# Both install-helper.sh, with nothing of systemd's: the starter on request alone, and one that is there left as it is without it.
printf '#!/bin/sh\nexit 0\n' > /usr/local/bin/systemctl; chmod 755 /usr/local/bin/systemctl; getent group render >/dev/null || groupadd render
for h in packaging/appimage tools/bc250-lodhw; do
	cp /r/$h/install-helper.sh /r/$h/kyty-lodhw.service /r/tools/kytyps5-native/kytylink-firewall.sh /p/; echo x > /p/kyty-lodhw
	who=; [ $h != packaging/appimage ] || who="--user one"
	run() { SUDO_GID=$G $as_if sh /p/install-helper.sh $who "$@" >/tmp/said 2>&1; }; as_if=
	run; ok "$h: not asked for" "$?$(ls $T 2>/dev/null)" 0
	run --gpu-priority; ok "$h: asked for" "$? $(stat -c %u:%g:%a $T)" "0 0:$G:750"
	echo old > $T; run; ok "$h: an older one is left alone" "$?$(cat $T)" 0old
	run --gpu-priority; ok "$h: and replaced on request" "$?$(getcap $T | sed 's/.* //')" 0cap_sys_nice=p
	for i in 1 2; do as_if="setpriv --bounding-set=-sys_nice"; run --gpu-priority; ok "$h: refused ($i), the helper is set up, the reason comes last" \
		"$?$(ls /etc/systemd/system/kyty-lodhw.service)$(tail -1 /tmp/said | grep -o "^--gpu-priority: .*the right here")" \
		"0/etc/systemd/system/kyty-lodhw.service--gpu-priority: kyty-gpu-right: installed as $T, but a program started by it does not get the right here"; done; as_if=
	run --remove; ok "$h: gone with the helper" "$?$(ls $T 2>/dev/null)" 0
done
mkdir $T; sh /p/kyty-gpu-right.sh install player 2>/dev/null; ok "a folder in its place" "$?$(ls $T)" 1; rmdir $T
exit $bad
