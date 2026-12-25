"""Check native collaboration entry points and host disconnect handling."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[3]


class NetworkContractTests(unittest.TestCase):
    def test_native_network_contract_and_host_disconnect_remain(self):
        header = (ROOT / 'src/systems/network/network_system.h').read_text(encoding='utf-8')
        for method in ('start_session', 'stop_session', 'start_discovery', 'connect_to_peer',
                       'broadcast_actor_create', 'broadcast_actor_transform_update',
                       'register_actor_identity', 'claim_actor_ownership', 'lock_object'):
            self.assertIn(method + '(', header)
        source = (ROOT / 'src/systems/network/network_system.cpp').read_text(encoding='utf-8')
        self.assertIn('is_connected_host_peer(info)', source)
        self.assertIn('stop_session_after_peer_disconnect = true', source)
        protocol = (ROOT / 'src/systems/network/protocol.h').read_text(encoding='utf-8')
        self.assertRegex(protocol, r'EDITOR_SYNC\s*=\s*0x[0-9A-Fa-f]+')


if __name__ == '__main__':
    unittest.main()
