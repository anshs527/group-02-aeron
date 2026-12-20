# Pick unique ephemeral loopback receiver ports under the checkout's UDP lock.
# The Aeron drivers bind after the probe sockets are closed.
setup_loopback_channels() {
  local root=$1 ports a_command a_event b_command b_event
  exec 9<"$root"
  flock -x -w 20 9
  ports=$(python3 - <<'PY'
import socket

sockets = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for _ in range(4)]
for sock in sockets:
    sock.bind(("127.0.0.1", 0))
print(*(sock.getsockname()[1] for sock in sockets))
PY
)
  read -r a_command a_event b_command b_event <<<"$ports"
  channels=(
    --a-command-channel "aeron:udp?endpoint=127.0.0.1:$a_command|interface=127.0.0.1"
    --a-event-channel "aeron:udp?endpoint=127.0.0.1:$a_event|interface=127.0.0.1"
    --b-command-channel "aeron:udp?endpoint=127.0.0.1:$b_command|interface=127.0.0.1"
    --b-event-channel "aeron:udp?endpoint=127.0.0.1:$b_event|interface=127.0.0.1"
  )
}
