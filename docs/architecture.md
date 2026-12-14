# Architecture

nerd-servo-buddy is the firmware that runs on the board. nerd-bus-servo is a servo-bus library that nerd-servo-buddy includes as a git submodule. Both are compiled into **one firmware image**, and that image is the only thing flashed to the board.

## Build and flash

```mermaid
flowchart TB
    subgraph repoApp["nerd-servo-buddy repo"]
        app["src/<br/>app code"]
        ptr["lib/nerd-bus-servo<br/>submodule pointer"]
    end

    lib["nerd-bus-servo repo<br/>servo library"]

    ptr -. "checks out" .-> lib
    app --> build["pio run"]
    lib --> build
    build --> bin[["firmware.bin<br/>app + library"]]
    bin -- "upload over USB" --> board["ESP32 board"]
```

- Changing the library means editing `lib/nerd-bus-servo`, rebuilding nerd-servo-buddy and flashing it. The library is never flashed by itself.
- The submodule pointer only tells git which library commit a fresh clone checks out. Moving the library forward takes a commit in each repo: the library change in nerd-bus-servo, then the new pointer in nerd-servo-buddy.

## On the board

```mermaid
flowchart TB
    browser["Browser<br/>servo-buddy.local"]
    host["PC or ROS 2<br/>tools/host_link.py, driver"]

    subgraph fw["firmware.bin on the ESP32"]
        direction TB
        subgraph appCode["nerd-servo-buddy code"]
            web["Web server + JSON API"]
            hl["Host link<br/>(binary protocol, failsafe)"]
            ui["OLED, LED, scan, names, safety"]
        end
        subgraph libCode["nerd-bus-servo code"]
            bus["ServoBusApi<br/>ping, read, write,<br/>sync write, sync_read_block"]
            servo["Servo, STSServo, SCServo"]
        end
        web --> servo
        hl --> bus
        ui --> servo
        servo --> bus
    end

    browser -- "Wi-Fi (HTTP)" --> web
    host -- "USB serial, 921600" --> hl
    bus -- "servo bus, 1 Mbps half duplex" --> servos["STS and SCS servos"]
```

When a host is active on USB, the web UI stops polling the bus and shows the host's readings instead (`host_is_active()`).
