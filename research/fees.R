# Kalshi's taker fee per contract, for one order of n contracts at `price` (dollars): 7% of n p(1 - p), rounded up to
# $0.0001. That is Kalshi's rule for direct members (docs.kalshi.com, Fee Rounding): balances are kept to $0.0001 and
# any overpayment within an order is refunded. A one-contract order on the demo exchange matched it on December 27, 2026.
# Until then the project assumed rounding up to the cent, which overstated the cost of one contract by up to 1 cent.
# Resting orders pay no fee on KXBTCD.
fee <- function(price, n = 1) ceiling(round(700 * n * price * (1 - price), 6)) / 10000 / n
