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

So the number of data writes equals the number of requests that passed thread 1 or are currently in thread 1 - which is 6, and the number of returned calls is 11. (The predicted number of returned calls was wrong since I was thinking of the number of calls made not the number that returned. The correct number is 10 since the last call stalls and does not return.)

### Simple Tests Output:
```
root@972b7ac392f6:/workspaces/cs352/project2# make simple
gcc -Wall -Wextra -g -I. -o tests_simple tests.c testlib.c blockservice.c  simple_journal.c -pthread
./tests_simple || true
Path: no-GenAI (NO_GENAI_PATH is 1 in tests.c)
FAIL protocol_random            seed 1    protocol: data issued for write 8 while write 7 is still in the same stage
     protocol_random            0/1 passed
FAIL fifo                       seed 1    protocol: data issued for write 2 while write 1 is still in the same stage
     fifo                       0/1 passed
FAIL hold_each_kind             seed 1    protocol: data issued for write 2 while write 1 is still in the same stage
     hold_each_kind             0/1 passed
FAIL pipeline                   seed 1    only 0 of 2 writes finished after 4 s; the journal is stuck (deadlock, lost wakeup, a write it never issued, or a write the test held and never released). First unfinished: write 1: its txe write was never issued
     pipeline                   0/1 passed
FAIL fill_count                 seed 1    Incorrect number of data writes (17)
     fill_count                 0/1 passed
0 of 5 tests passed every run
```

### Final Implementation All Tests:
```
root@972b7ac392f6:/workspaces/cs352/project2# ./tests all 1 100
Path: no-GenAI (NO_GENAI_PATH is 1 in tests.c)
PASS protocol_random            100/100  random completion order: protocol, all done, FIFO
PASS fifo                       100/100  write_complete in request order
PASS hold_each_kind             100/100  each kind restricts all writes from finishing
PASS pipeline                   100/100  holding at one stage lets previous stages finish additional work, and nothing more
PASS fill_count                 100/100  holding part of the pipeline causes the rest to fill as expected
5 of 5 tests passed every run
```

### Buffer Synchronization Correctness:
The three semaphores used in each buffer ensure that no data races can occur. The 'mutex' semaphore only allows a single thread to aquire its resource at a time, which means that the raw data can only be read from/written to by a single thread at a time, which protects against low-level races. Similarly, the individual slots in the raw buffer are protected by the resource tracking of the 'empty' and 'full' semaphores. Resources are only posted to each after each put/get is completed, and resources are waited for before operations can be started, thus no slot can be overwritten before it is read, and no slot can be read before it is written to. The number of resources also stays consistent since operations only wait/post exactly one resource, thus the total number being used is constant (the size of the buffer). 
