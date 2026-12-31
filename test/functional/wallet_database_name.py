# Copyright (c) 2026 The Bitcoin developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""A wallet named "database" shares its folder with the log files of the default
wallet. Closing the default wallet must remove only the log files."""

import os

from test_framework.test_framework import BitcoinTestFramework
from test_framework.util import assert_equal


class WalletDatabaseNameTest(BitcoinTestFramework):
    num_nodes = 1
    setup_clean_chain = True
    requires = {"wallet"}

    def run_test(self):
        node = self.nodes[0]
        folder = os.path.join(node.datadir, self.chain, "wallets", "database")

        node.createwallet("database")
        address = node.get_wallet_rpc("database").getnewaddress()
        node.unloadwallet("database")

        self.restart_node(0)
        assert "" in node.listwallets()
        self.stop_node(0)
        assert os.path.exists(os.path.join(folder, self.wallet_data_filename))
        assert_equal([f for f in os.listdir(folder) if f.startswith("log.")], [])

        self.start_node(0)
        node.loadwallet("database")
        assert node.get_wallet_rpc("database").getaddressinfo(address)["ismine"]


if __name__ == "__main__":
    WalletDatabaseNameTest().main()
