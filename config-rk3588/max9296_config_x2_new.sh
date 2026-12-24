#!/bin/bash

if [ $# -ne 4 ]; then
    echo "Error: Missing required parameters."
    echo "Usage: $0 -s <i2c_switch> -a <i2c_addr>"
    echo "Example: $0 -s 9 -a 48"

fi

while getopts "s:a:" opt; do
    case $opt in
        s) I2C_SWITCH="$OPTARG" ;;
        a) I2C_ADDR="$OPTARG" ;;
        *)
            echo "Invalid option: -$OPTARG"
            echo "Usage: $0 -s <i2c_switch> -a <i2c_addr>"
            ;;
    esac
done

if [ -z "$I2C_SWITCH" ] || [ -z "$I2C_ADDR" ]; then
    echo "Error: Both -s and -a parameters are required."
    echo "Usage: $0 -s <i2c_switch> -a <i2c_addr>"
    echo "Example: $0 -s 9 -a 48"
fi

if ! [[ "$I2C_SWITCH" =~ ^[0-9A-Fa-f]+$ ]] || ! [[ "$I2C_ADDR" =~ ^[0-9A-Fa-f]+$ ]]; then
    echo "Error: I2C_SWITCH and I2C_ADDR must be positive integers."
    echo "Usage: $0 -s <integer> -a <integer>"
fi

deser_addr=0x$I2C_ADDR

echo "I2C Switch: $I2C_SWITCH"
echo "I2C Address: $I2C_ADDR"
echo "Deser Address: $deser_addr"

ser_addr=0x40
ser_addr1=0x41
ser_addr2=0x42
# max9296 3Gbps
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x01 0x01
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x03 0x13 0x00
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x03 0x40
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x06 0xdf
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x4a 0x50
sleep 1
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x21 # Link A
sleep 0.5

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr 0x00 0x00 0x82
sleep 0.2

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xbe 0x00
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x06 0xb0
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0xf0 0x59
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x03 0x03
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xd3 0x84
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xd5 0x08
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x18 0x5e
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xbe 0x10
sleep 0.2

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x57 0x12
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x5b 0x11
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x6b 0x16
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x73 0x17
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x7b 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x83 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x93 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x9b 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0xa3 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0xab 0x36
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x8b 0x36

i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x22 # Link B
sleep 0.5
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr 0x00 0x00 0x84
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x23
sleep 0.5

# camera max9295-2 trigger MFP8
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xd3 0x85

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xbe 0x00
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x06 0xb0
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0xf0 0x59
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x03 0x03
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xd3 0x84
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xd5 0x08
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x18 0x5e
sleep 0.2
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xbe 0x10
sleep 0.2

i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x22
sleep 0.5
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xd3 0x84
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x02 0xd5 0x08

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x57 0x12
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x5b 0x11

# Mainboard max9296 trigger MFP6
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x23
sleep 0.5
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x02 0xc2 0x83
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x02 0xc3 0xa8
# camera max9295-1 trigger MFP8
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xd3 0x85
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x21
sleep 0.5
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xd3 0x84
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x02 0xd5 0x08
# camera max9295-2,Pipe Y
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x23
sleep 0.5
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x11 0x25
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x08 0x7f
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x14 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x16 0x5e
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x18 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x03 0x1a 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x02 0xf3
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x01 0x40  #MAX9295_2 , 3Gbps
# camera max9295-1,Pipe X
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x11 0x15
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x08 0x7f
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x14 0x5e
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x16 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x18 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x03 0x1a 0x62
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x02 0xf3
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x01 0x40  #MAX9295_1 , 3Gbps

i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x01 0x01 #MAX9296 , 3Gbps
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x03 0x30 0x04
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x02 0xf3

# PIPE Y YUV422 8bit VC1
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x8b 0x07
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0xad 0x15
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x8d 0x1e
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x8e 0x5e
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x8f 0x00
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x90 0x40
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x91 0x01
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x92 0x41
# PIPE X YUV422 8bit VC0
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x0b 0x07
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x2d 0x15
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x0d 0x1e
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x0e 0x1e
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x0f 0x00
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x10 0x00
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x11 0x01
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x04 0x12 0x01

i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr1 0x00 0x01 0x04
i2ctransfer -y -f $I2C_SWITCH w3@$ser_addr2 0x00 0x01 0x04
i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x01 0x01

i2ctransfer -y -f $I2C_SWITCH w3@$deser_addr 0x00 0x10 0x33
