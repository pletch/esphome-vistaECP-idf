# Isolated board: wiring list

Column and row numbers are those on the component-side drawing. Bare runs are tinned wire on
the underside; insulated runs go point to point.

| Net | Type | From | To | Route (column,row) |
|---|---|---|---|---|
| +12V_F | bare | C8 | PS1.2 +Vin | 6,14 → 9,14 → 9,12 |
| +12V_F | bare | L2 | hole 7,14 | 7,15 → 7,14 |
| +12V_F | bare | PS1.2 +Vin | C10.+ | 9,12 → 9,11 → 6,11 → 6,12 |
| +12V_IN | bare | J7.1 +12V | D6.K | 0,14 → 2,14 |
| +12V_IN | bare | hole 1,14 | F2 | 1,14 → 1,15 → 2,15 |
| +12V_PTC | bare | F2 | L2 | 4,15 → 6,15 |
| +5V_B | bare | R8 | C2 | 6,0 → 10,0 → 10,2 |
| +5V_B | bare | U1.O | U3.1 VCC1 | 10,1 → 11,1 → 11,2 → 12,2 |
| +5V_B | insulated | C2 | R9 | 10,2 → 8,6 |
| +5V_B | insulated | R9 | U3.7 EN1 | 8,6 → 12,8 |
| GND_B | bare | J1.3 BLK | hole 3,5 | 0,5 → 3,5 |
| GND_B | bare | D1.A | D3.A | 2,2 → 3,2 → 3,6 → 2,6 |
| GND_B | bare | D2.A | hole 3,4 | 2,4 → 3,4 |
| GND_B | bare | hole 3,3 | Q4.E | 3,3 → 5,3 |
| GND_B | bare | hole 3,6 | R7 | 3,6 → 4,6 |
| GND_B | bare | hole 3,5 | Q2.E | 3,5 → 6,5 |
| GND_B | bare | U1.G | U3.2 GND1 | 9,1 → 9,3 → 12,3 |
| GND_B | bare | C1 | hole 9,3 | 8,3 → 9,3 |
| GND_B | bare | Q3.E | U3.8 GND1 | 10,8 → 10,9 → 12,9 |
| GND_B | insulated | Q2.E | C1 | 6,5 → 8,3 |
| GND_B | insulated | Q2.E | Q3.E | 6,5 → 10,8 |
| GND_IN | bare | J7.2 0V | PS1.1 -Vin | 0,12 → 1,12 → 1,13 → 8,13 → 8,12 |
| GND_IN | bare | hole 5,13 | C10.- | 5,13 → 5,12 |
| GRN | bare | J1.4 GRN | R5 | 0,7 → 4,7 |
| GRN | bare | D3.K | R12 | 2,7 → 2,10 |
| MON_B | bare | U3.4 INB | Q2.C | 12,5 → 7,5 → 7,7 → 6,7 |
| Q1B | bare | R1 | Q1.B | 9,7 → 9,8 → 8,8 |
| Q1C | bare | Q1.C | R12 | 8,9 → 8,10 → 7,10 |
| Q2B | bare | Q2.B | R5 | 6,6 → 5,6 → 5,7 |
| Q3B | bare | R3 | Q3.B | 11,7 → 10,7 |
| Q3B | bare | R3 | R11 | 11,7 → 11,8 |
| Q3C | bare | Q3.C | R1 | 10,6 → 9,6 |
| Q4B | bare | R4 | Q4.B | 4,1 → 4,2 → 5,2 |
| RED | bare | J1.2 RED | D2.K | 0,3 → 2,3 |
| RED | insulated | Q1.E | R10 | 8,7 → 9,9 |
| RED | insulated | D4.A | Q1.E | 7,3 → 8,7 |
| RED | insulated | D2.K | D4.A | 2,3 → 7,3 |
| RED_D | bare | D4.K | C1 | 7,2 → 8,2 |
| RED_D | bare | U1.I | C1 | 8,1 → 8,2 |
| RX_B | bare | Q4.C | U3.3 INA | 5,1 → 6,1 → 6,4 → 12,4 |
| TX_B | bare | U3.5 OUTC | R3 | 12,6 → 11,6 |
| YEL | bare | J1.1 YEL | R4 | 0,1 → 3,1 |
| +5V_ISO | bare | J5.1 5VIN | C7 | 27,0 → 36,0 → 36,1 |
| +5V_ISO | bare | hole 32,0 | D8.K | 32,0 → 32,1 |
| +5V_ISO | bare | hole 33,0 | D7.K | 33,0 → 33,1 |
| +5V_ISO | bare | hole 34,0 | D5.K | 34,0 → 34,1 |
| 3V3 | bare | U3.16 VCC2 | J4.1 3V3 | 15,2 → 16,2 → 16,0 → 17,0 |
| 3V3 | bare | C6 | J8.2 VCC | 33,6 → 33,8 |
| 3V3 | insulated | J4.1 3V3 | C6 | 17,0 → 33,6 |
| 3V3 | insulated | U3.16 VCC2 | U3.10 EN2 | 15,2 → 15,8 |
| CC1 | bare | J6.2 CC1 | R14 | 30,13 → 30,5 |
| CC2 | bare | J6.7 CC2 | R15 | 35,13 → 35,4 |
| CSN | insulated | J4.5 IO7 | J8.4 CSN | 17,4 → 33,9 |
| GDO0 | insulated | J5.13 IO21 | J8.3 GDO0 | 27,12 → 32,9 |
| GND_ISO | bare | U3.15 GND2 | C4 | 15,3 → 16,3 |
| GND_ISO | bare | R13 | U3.9 GND2 | 16,7 → 16,9 → 15,9 |
| GND_ISO | bare | hole 16,9 | J4.14 GND | 16,9 → 16,13 → 17,13 |
| GND_ISO | bare | PS1.7 -Vout | C9 | 14,12 → 14,14 → 16,14 → 16,15 |
| GND_ISO | bare | J5.2 GND | R14 | 27,1 → 31,1 → 31,5 |
| GND_ISO | bare | hole 31,4 | J6.8 GND | 31,4 → 34,4 → 34,2 → 36,2 → 36,13 |
| GND_ISO | bare | hole 35,2 | R15 | 35,2 → 35,3 |
| GND_ISO | bare | R14 | J8.1 GND | 31,5 → 31,6 → 32,6 → 32,8 |
| GND_ISO | bare | hole 16,13 | hole 16,14 | 16,13 → 16,14 |
| GND_ISO | bare | J6.8 GND | J5.15 GND | 36,13 → 36,14 → 27,14 |
| GND_ISO | bare | J4.14 GND | J5.15 GND | 17,13 → 26,13 → 26,14 → 27,14 |
| GND_ISO | insulated | C4 | R13 | 16,3 → 16,7 |
| MISO | insulated | J4.3 IO5 | J8.7 MISO | 17,2 → 32,11 |
| MON | insulated | U3.13 OUTB | J4.8 IO17 | 15,5 → 17,7 |
| MOSI | insulated | J4.2 IO4 | J8.6 MOSI | 17,1 → 33,10 |
| RX | bare | U3.14 OUTA | J4.6 IO15 | 15,4 → 16,4 → 16,5 → 17,5 |
| SCK | insulated | J4.4 IO6 | J8.5 SCK | 17,3 → 32,10 |
| TX | bare | U3.12 INC | J4.7 IO16 | 15,6 → 17,6 |
| USB_DN | insulated | J4.11 IO19 | J6.5 D- | 17,10 → 33,13 |
| USB_DP | insulated | J4.12 IO20 | J6.4 D+ | 17,11 → 32,13 |
| VBUS_F | bare | F1 | D8.A | 32,3 → 32,2 |
| VCONV | bare | L1 | C9 | 14,15 → 15,15 |
| VCONV | insulated | C9 | D7.A | 15,15 → 33,2 |
| VOUT_RAW | bare | PS1.6 +Vout | L1 | 13,12 → 13,15 |
| VUSB | bare | J6.1 VUSB | F1 | 29,13 → 29,3 → 30,3 |
