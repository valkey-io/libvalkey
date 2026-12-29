#!/bin/bash
#
# Test of a MOVED redirect from a node that resets the connection right after
# the reply.
#
# If the reset arrives before the client sends CLUSTER SLOTS on that
# connection, the send fails and the slotmap is updated synchronously before
# the GET is resent. Otherwise CLUSTER SLOTS is pipelined and the slotmap is
# updated when reading its reply fails, before the GET reply is returned. Both
# updates reconnect to node #1, which comes first in the client's node table
# since the node dict's hash is unseeded.
#
# A use of a freed node in the synchronous case is only reliably detected in a
# build with AddressSanitizer.
#
# Usage: $0 /path/to/clusterclient-binary

clientprog=${1:-./clusterclient}
testname=moved-redirect-reset-test

# Sync processes waiting for CONT signals.
perl -we 'use sigtrap "handler", sub{exit}, "CONT"; sleep 1; die "timeout"' &
syncpid1=$!;
perl -we 'use sigtrap "handler", sub{exit}, "CONT"; sleep 1; die "timeout"' &
syncpid2=$!;

# Start simulated valkey node #1
timeout 5s ./simulated-valkey.pl -p 7403 -d --sigcont $syncpid1 <<'EOF' &
EXPECT CONNECT
EXPECT ["CLUSTER", "SLOTS"]
SEND [[0, 16383, ["127.0.0.1", 7403, "nodeid7403"]]]
EXPECT ["GET", "foo"]
SEND -MOVED 12182 127.0.0.1:7404
RESET

# Slotmap update after the reset.
EXPECT CONNECT
EXPECT ["CLUSTER", "SLOTS"]
SEND [[0, 16383, ["127.0.0.1", 7404, "nodeid7404"]]]
EXPECT CLOSE
EOF
server1=$!

# Start simulated valkey node #2
timeout 5s ./simulated-valkey.pl -p 7404 -d --sigcont $syncpid2 <<'EOF' &
EXPECT CONNECT
EXPECT ["GET", "foo"]
SEND "bar"
EXPECT CLOSE
EOF
server2=$!

# Wait until both nodes are ready to accept client connections
wait $syncpid1 $syncpid2;

# Run client
timeout 5s "$clientprog" --events 127.0.0.1:7403 > "$testname.out" <<'EOF'
GET foo
EOF
clientexit=$?

# Wait for servers to exit
wait $server1; server1exit=$?
wait $server2; server2exit=$?

# Check exit statuses
if [ $server1exit -ne 0 ]; then
    echo "Simulated server #1 exited with status $server1exit"
    exit $server1exit
fi
if [ $server2exit -ne 0 ]; then
    echo "Simulated server #2 exited with status $server2exit"
    exit $server2exit
fi
if [ $clientexit -ne 0 ]; then
    echo "$clientprog exited with status $clientexit"
    exit $clientexit
fi

# Check the output from clusterclient
expected="Event: slotmap-updated
Event: ready
Event: slotmap-updated
bar
Event: free-context"

diff -u "$testname.out" <(echo "$expected") || exit 99

# Clean up
rm "$testname.out"
