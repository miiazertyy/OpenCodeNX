# Jobs: numbering, what jobs lists and when a finished job leaves the table,
# wait and kill on jobs that are gone, and jobs seen from a subshell.
# bash 5.2 pads the state to 24 columns and 5.3 to 27 (nxsh does as 5.3),
# so the spaces after it are squeezed.
{
    sleep 0.1 & wait $!
    sleep 0.3 & jobs
    wait
    sleep 0.1 &
    sleep 0.5; jobs; echo ---
    jobs; sleep 0.3 & jobs
    wait %1 2>/dev/null; echo "rc=$?"
    wait
    sleep 0.3 & false & sleep 0.8; wait; jobs; echo "end"
    sleep 1.2 & sleep 1 & false & sleep 0.3; jobs -l | sed -E "s/^(\[[0-9]+\].) +[0-9]+ /\1 PID /"; echo --; jobs
    wait; p=$!; wait $p 2>/dev/null; echo "again=$?"; wait %1 2>/dev/null; echo "rc=$?"
    (exit 3) & q=$!; wait $q; echo "status=$?"; kill $q 2>/dev/null; echo "k=$?"
    for t in 1 2; do sleep 0.1 & done; false & sleep 0.6; jobs; jobs
    # A list of pids made in a subshell leaves the jobs to wait for.
    true & false & sleep 0.4
    for p in $(jobs -p); do wait $p; echo "w=$?"; done
    jobs; echo "n=$(jobs | wc -l)"
    sleep 2 & kill %1; wait %1; echo "killed=$?"
    jobs
    # A job that finished while wait waited for another one stays, if it is $!.
    sleep 0.6 & sleep 0.1 & wait; jobs; jobs
    # wait PID twice: the status is kept after the job leaves the table.
    (exit 4) & p=$!; sleep 0.4; jobs; wait $p; echo "a=$?"; wait $p; echo "b=$?"
    # wait -n and -p, %name and %?text, + and -.
    sleep 1 & sleep 2 & (exit 5) &
    sleep 0.3; wait -n -p who; echo "n=$? $([ "$who" = "$!" ] && echo last)"
    jobs %sleep 2>&1; jobs %?2; jobs %+; jobs %-; jobs %9 2>&1; echo "rc=$?"
    wait -n; echo "n=$?"; wait -n; echo "n=$?"; wait -n; echo "n=$?"
    # disown: the job leaves the table.
    sleep 0.2 & disown; jobs; echo "after disown"
    wait
} > out.txt
sed -E 's/(Running|Done|Exit [0-9]+|Terminated) +/\1 /' out.txt
