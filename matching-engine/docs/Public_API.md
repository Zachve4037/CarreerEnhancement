# Public API DOC

The binary command/result API is defined in [Binary_protocol.md](Binary_protocol.md).
## Commands
* **NEW** - for creating new order
* **BUY** - for changing order side to *BUY* side
* **SELL** - for changing order side to *SELL* side
* **CANCEL** - for cancelling order

## Order manipulation
*NEW 1 1 BUY 10500 10* - creates new order on account 1 with id 1 and put it to *BUY* side, wanting to buy with price 10500 and quantity 10
NEW requires exactly 6 tokens: fewer produce *MissingArgument*, more produce *UnexpectedArgument*.
*CANCEL 1 1* - cancel order on account 1 with id 1

### Table of tokens
| Position | Meaning |
| ------------- |:-------------:|
| 1 | OrderCommand { NEW, CANCEL } - creating or cancelling order|
| 2 | AccountId - must be greater than 0|
| 3 | OrderId - must be greater than 0|
| 4 | OrderSide { BUY / SELL } - assigning orders side|
| 5 | OrderPrice - must be greater than 0|
| 6 | OrderQuantity - cannot be equal to 0|

CANCEL requires exactly 3 tokens: `CANCEL account_id order_id`.

### What is implemented
 * order insertion and matching
 * partial and full executions
 * order cancellation
 * order replacement
 * client request deduplication
 * repeated new-order requests aren't executed twice
 * repeated cancellations return the cached result
 * repeated replacements return the cached result
 * reusing a request ID with different payload is rejected
 * rejected requests are cached, so retries remain consistent
 * in-memory command history
 * explicit command ordering
 * rejection of out-of-order commands
 * deterministic order-book and execution results for the tested scenarios
 * recorder / replayer with seed and checksum validation

### Limitations
 * In-memory cache - Restarting the application loses the request history
 * Unbounded cache - Processed requests are never removed, so production software would need a retention policy.
