# Run from the project root: Rscript research/convert/tests/test_decode.R
library(testthat)
source("research/convert/compile.R")
compile_decoder("research/convert")

raw_file <- function(..., cut = 0) {
  f <- tempfile(fileext = ".jsonl.zst")
  z <- memCompress(charToRaw(paste0(c(...), "\n", collapse = "")), "zstd")
  writeBin(z[seq_len(length(z) - cut)], f)
  f
}
line <- function(d, r = "1798250976629277704", c = 7) sprintf('{"r":%s,"c":%s,"d":%s}', r, c, d)
dec <- function(stream, ..., state = NULL) decode_file(raw_file(...), stream, state)
snap <- function(levels, seq = 1, clock = 10)
  sprintf('{"type":"orderbook_snapshot","sid":1,"seq":%d,"msg":{"market_ticker":"T1","clock":%d%s}}', seq, clock, levels)
delta <- function(p, q, seq = 2) sprintf(
  '{"type":"orderbook_delta","sid":1,"seq":%d,"msg":{"market_ticker":"T1","clock":11,"price_dollars":"%s","delta_fp":"%s","side":"no","ts_ms":1798250976777}}', seq, p, q)
i64 <- bit64::as.integer64

test_that("Kalshi prices, sizes, and nanosecond times are exact", {
  t <- dec("kalshi_book", line(snap(',"yes_dollars_fp":[["0.0100","294989.00"],["0.9950","2674.92"]]')), line(delta("0.5700", "-54.10")))$tables$kalshi_book
  expect_equal(as.numeric(t$price_e4), c(100, 9950, 5700))
  expect_equal(as.numeric(t$size_e2), c(29498900, 267492, -5410))
  expect_equal(as.character(t$side), c("yes", "yes", "no"))
  expect_equal(as.character(t$kind), c("snapshot", "snapshot", "delta"))
  expect_equal(as.character(t$recv_ns[1]), "1798250976629277704")
  expect_true(is.na(t$ts_ms[1]))
  expect_equal(as.character(t$ts_ms[3]), "1798250976777")
})

test_that("an empty snapshot keeps one row", {
  t <- dec("kalshi_book", line(snap("")))$tables$kalshi_book
  expect_equal(nrow(t), 1)
  expect_true(is.na(t$side) && is.na(t$price_e4))
})

test_that("bad messages are counted, skipped whole, and never rounded", {
  good <- line(delta("0.5000", "1.00"))
  r <- dec("kalshi_book", good, line(delta("0.12345", "1.00")), '{"r":1,"c":1,"d":{"type":', line(delta("abc", "1.00")),
           line(snap(',"yes_dollars_fp":[["0.0100","1.00"],["0.0200","x"]]')), good)
  expect_equal(r$bad, 4)
  expect_equal(r$lines, 6)
  expect_equal(nrow(r$tables$kalshi_book), 2)
  expect_match(r$first_error, "too many decimals")
})

test_that("a file cut off by a crash is flagged", {
  lines <- vapply(1:2000, function(i) line(delta(sprintf("0.%04d", i), sprintf("%d.00", (i * 7919) %% 10007), i)), "")
  whole <- decode_file(raw_file(lines), "kalshi_book")
  expect_false(whole$truncated)
  expect_equal(whole$lines, 2000)
  expect_true(decode_file(raw_file(lines, cut = 200), "kalshi_book")$truncated)
})

cb <- function(type, body, t = "2026-12-26T03:04:15.507212Z") sprintf('{"type":"%s","product_id":"BTC-USD",%s,"time":"%s"}', type, body, t)
cb_snap <- cb("snapshot", '"asks":[["101.00","1.0"],["102.00","2.0"]],"bids":[["100.00","3.0"],["99.00","4.0"]]')

test_that("Coinbase best prices follow the book, only when they change", {
  q <- dec("coinbase_book", line(cb_snap),
           line(cb("l2update", '"changes":[["buy","98.00","9.0"]]')),                        # deep level: no row
           line(cb("l2update", '"changes":[["sell","101.00","0.00000000"]]')),               # best ask removed
           line(cb("l2update", '"changes":[["buy","100.50","0.5"],["sell","101.50","0.7"]]')))$tables$quote
  expect_equal(q$bid, c(100, 100, 100.5))
  expect_equal(q$ask, c(101, 102, 101.5))
  expect_equal(q$ask_size, c(1, 2, 0.7))
  expect_equal(as.character(q$exchange_ns[1]), "1798254255507212000")
})

test_that("the Coinbase book carries into the next file, but not across connections", {
  a <- dec("coinbase_book", line(cb_snap))
  up <- cb("l2update", '"changes":[["buy","100.00","0"]]')
  b <- dec("coinbase_book", line(up), state = a$state)
  expect_equal(c(b$tables$quote$bid, b$tables$quote$bid_size), c(99, 4))
  other <- dec("coinbase_book", line(up, c = 8), state = a$state)
  expect_equal(other$unusable, 1)
  expect_equal(nrow(other$tables$quote), 0)
})

test_that("taker side is right for each exchange", {
  side <- function(s, d) as.character(dec(s, line(d))$tables$trade$taker_side)
  # Coinbase reports the resting side, so a resting sell means the taker bought.
  expect_equal(side("coinbase_trade", '{"type":"match","trade_id":1,"side":"sell","size":"1","price":"2","time":"2026-12-26T03:04:15.5Z"}'), "buy")
  expect_equal(side("kraken_trade", '{"channel":"trade","type":"update","data":[{"side":"sell","price":1.5,"qty":2,"trade_id":3,"timestamp":"2026-12-26T03:04:17.438118Z"}]}'), "sell")
  expect_equal(side("bitstamp_trade", '{"data":{"id":1,"amount_str":"1","price_str":"2","type":1,"microtimestamp":"1798254286352000"},"event":"trade"}'), "sell")
  expect_equal(side("gemini_trade", '{"E":1798254336620453477,"s":"btcusd","t":5,"p":"1","q":"2","m":false}'), "buy")
})
