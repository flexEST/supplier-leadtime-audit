# Supplier Lead-Time Audit

Reconstruct how purchase orders looked at the end of a past day. Join PO lines to partial receipts, distinguish late completions from open late orders, and see each supplier's on-time fulfillment without letting today's receipts leak into last month's numbers.

## Run the demo

Requires a C++20 compiler. No package installs or network access.

```sh
c++ -std=c++20 -O2 -Wall -Wextra -Wpedantic main.cpp -o leadtime
./leadtime --orders examples/orders.csv --receipts examples/receipts.csv --as-of 2026-11-25
./leadtime --orders examples/orders.csv --receipts examples/receipts.csv --as-of 2026-11-25 --json
```

North Harbor meets 1 of 3 due promises. One receipt on Nov 30 and another on Dec 20 are excluded. Rerun with Dec 1 as the cutoff to see PO-121 move from open overdue to complete late. JSON includes the per-line audit trail, supplier statistics, and cutoff exclusions.

## Import your data

| File | Required columns |
| --- | --- |
| Orders | `po_id,line_id,supplier,ordered_on,promised_on,quantity` |
| Receipts | `receipt_id,po_id,line_id,received_on,quantity` |

Use UTF-8 CSV with headers, valid calendar dates in `YYYY-MM-DD`, and positive whole units. The order of columns and receipts doesn't matter. The pair `(po_id,line_id)` identifies each PO line, and each receipt row needs a globally unique ID (use an ID per allocation if a shipment covers multiple lines). The tool rejects duplicates, unmatched receipts, receipts before purchase, and cumulative over-receipts, even if the offending records are after the cutoff. It exits 1 with a source line on invalid CSV, instead of emitting misleading KPIs.

## Read the metrics

- **Promise met** means the whole line was received on or before its promised date. The denominator includes only orders with a promise due by the **inclusive, end-of-day cutoff**, including due orders still open. Future promises aren't scored, even if already fulfilled early.
- **Complete** is the first day cumulative receipts reach the ordered quantity. Same-day receipts and unordered inputs are fine. Open due-on-cutoff lines are called out separately from older overdue lines, but their missed promise is still included at the end-of-day cutoff.
- **Lead days p50/p90** are nearest-rank percentiles over completed lines only, in calendar days from order to final receipt. Open lines are censored from these descriptive percentiles; they are not estimates of the full lead-time distribution.
- This is line-weighted, not quantity- or spend-weighted. It uses the promise date in your export, not promise revision history. Cancellations, negative adjustments, fractional quantities, and returns need preprocessing.

## Verify

```sh
python3 -m unittest -v
```

The test harness builds the CLI and exercises cutoff boundaries, partial fulfillment, future data, quoting, invalid records, numeric overflow, and empty KPI cohorts.
