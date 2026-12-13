# How much does the last auction rule matter?

A buyer will pay up to 101 for five units. A seller offers five at 99.
Both 99 and 101 trade five units with no imbalance. This simulator chooses
101. Reflect the orders about 100 and swap the sides. The book looks
identical, so it chooses 101 again. The tie-break favors the higher price
even though the orders are symmetric.

## Run the experiment

Build the [default targets](../README.md) and run `./build/auction_study`.
The [experiment](../tools/auction_study.cpp) uses the actual C++ book.
It does not need a data download.

At each of 99, 100 and 101, put zero to three units on each side. Each
of the 4⁶ = 4,096 configurations occurs once. For each book, ask what
would trade if the auction closed now, then mirror every order as above.

| Result | Books |
| --- | ---: |
| No executable volume | 208 |
| Unique price after the first two rules | 3,492 |
| Tied prices one tick apart | 360 |
| Tied prices two ticks apart | 36 |

In 396 of the 3,888 books that traded (10.19%), changing only the final
rule changed the price. The mean chosen price was 100.0556. The mean
under a lower-price tie-break would be 99.9444. Matched volume was
unchanged. These frequencies follow from the specified grid and equal
weighting. Estimating an exchange frequency would require auction data
and that venue's actual rules.

**Why reflection works.** Reflecting a candidate price maps demand to
supply and vice versa, preserving both matched volume and absolute
imbalance. The highest tied price in the mirror maps back to the lowest
tied price in the original. The gap between them is the effect of the
final rule, measured in ticks. The code checks volume and absolute
imbalance for every reflected pair.

## Why the sixth extra unit moves the price

The second experiment starts with bids of 3, 4 and 1 units at 99, 100
and 101, and asks of 2, 4 and 5 at the same prices. Increase only the
bid size at 101.

| Extra bid units | Price | Matched units | Buy minus sell quantity at that price |
| ---: | ---: | ---: | ---: |
| 0 | 100 | 5 | −1 |
| 1 | 100 | 6 | 0 |
| 5 | 100 | 6 | +4 |
| 6 | 101 | 7 | −4 |

At five extra units, both 100 and 101 trade six units. The absolute
imbalances are four and five, so 100 wins. The next unit allows seven
to trade at 101. The price changes even though the order limit did not.

## Matching contract

For every **submitted price** p, demand D is all remaining buy quantity
at or above p. Supply S is all remaining sell quantity at or below p.
Both include hidden reserve. Rank candidates in this order.

1. Maximize min(D, S).
2. Minimize |D − S|.
3. Choose the highest remaining candidate.

`OrderBook::indicativeAuction()` returns an optional price in ticks,
matched quantity and signed imbalance D − S. It returns no value when
no trade is possible. A preview does not consume orders. `runAuction()`
uses that same decision, then fills at one price, best limit first and
FIFO within a level. A replenished iceberg peak rejoins the tail.

The sweep starts with all eligible bids. At each ascending candidate,
include sells at that price **before** evaluating it and remove buys
at that price **after** evaluating it. This keeps both sides eligible
at equal prices. Each crossed level is visited a constant number of times.
The algorithm buffers crossed bid levels. A ladder may also scan empty
bitmap words. Execution and removal costs depend on the backend.

The [reference test](../tests/test_auction.cpp) recomputes both sums from
every original order at every price, then searches the remaining tickets
for each next fill. It checks 4,096 configurations on a separate, uneven
grid, 1,000 seeded books with repeated prices and iceberg peaks, and one
book with aggregate size above 32 bits, for each of three backends.
It checks the indication twice, every fill, remaining IDs and internal
consistency.

See [sources and limits](research.md) and [measured costs](../results/scaling.md).
