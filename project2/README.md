### 3.3 Prediction:
With request 1's TxE held and `3 * BUFFER_SIZE + 5` requests made by a client, we can work backwards to figure out where all the requests will end up:
- The first request will end up being processed by thread 2, but stuck waiting for TxE completion because it is artificially paused (therefore this `request_write` call will return).
- The next `BUFFER_SIZE` (4) requests will end up in buffer 2 waiting to be processed by thread 2 (therefore these 4 `request_write` calls will also return).
- The next request will finish processing on thread 1 but get stuck there since buffer 2 is full (thus this `request_write` call will return).
- The next `BUFFER_SIZE` (4) requests will end up in buffer 1 waiting to be processed by thread 1 (therefore these 4 `request_write` calls will return).
- Any additional calls to `request_write` will not return since they will be waiting for a free slot in buffer 1.

Therefore, the number of requests at each stage are:
- `request_write` : `3 * BUFFER_SIZE + 5 - 2 * BUFFER_SIZE - 2 = BUFFER_SIZE + 3 = 7` (all requests on the same thread means 1 will be stuck, 6 left not requested)
- Buffer 1 : `BUFFER_SIZE` (4)
- Thread 1 : 1
- Buffer 2 : `BUFFER_SIZE` (4)
- Thread 2 : 1
- Buffer 3 : 0
- Thread 3 : 0

So the number of data writes equals the number of requests that passed thread 1 or are currently in thread 1 - which is 6, and the number of returned calls is 11.
