# สถานะ Requirements (Final Project)

Snapshot วันที่ 2026-12-04 จากการอ่านโค้ดบน `rewrite-from-scratch` (commit `07e686d`) เทียบกับ Project Description ยังไม่ได้ build หรือรันบนฮาร์ดแวร์จริง

## Minimum requirements (ขาดข้อละ −2)

| ข้อ | สถานะ | หลักฐานในโค้ด |
|---|---|---|
| M1 เซ็นเซอร์ ≥5 ชนิด (node ≥2, gateway ≥2) | ผ่าน | node มี DS18B20, TDS, water level ส่วน gateway มี HX711 (น้ำหนัก) และไมค์ INMP441 |
| M2 actuator ≥1 | **ไม่ผ่าน** | ไม่พบ pump, servo หรือ relay ใน firmware ลำโพง/TTS ไม่นับเป็น actuator |
| M3 node → gateway | ผ่าน | ส่งผ่าน UART ด้วยรูปแบบ `K1,<kind>,<value>` |
| M4 AI ที่ควบคุม actuator หรือตัดสินใจ | **ยังไม่ครบ** | มี AI คือ Typhoon ASR แปลงเสียงเป็นข้อความ แต่ผลลัพธ์ไม่ได้ไปควบคุมอะไร และ gateway ไม่ได้ดึงเสียง TTS มาเล่น |
| M5 cloud + dashboard | ผ่าน | Supabase เก็บข้อมูลดิบ มี dashboard บน Render |
| M6 notification | **ไม่ผ่าน** | ไม่พบ LINE, Telegram, Discord หรืออีเมลในโค้ด |
| M7 safety | ไม่เห็นปัญหา | ไม่มีไฟ 220V หรือชิ้นส่วนที่เคลื่อนไหว |
| M8 Git สาธารณะ | ผ่าน | ผู้ commit มี 4 คน (Theanrawich, TanakritOnjinda, nat06-dot และอีกอีเมลหนึ่งของ Theanrawich) ต้องเช็กว่าครบทุกคนในกลุ่ม |

## Embedded Engineering Depth (เต็ม 10) ประเมินได้ราว 8

แต่ละข้อ 2 คะแนน (1 คะแนนถ้าทำได้บางส่วนหรืออธิบายไม่ครบ) รวมสูงสุด 10

| ข้อ | คะแนนที่คาด | หลักฐาน / เหตุผล |
|---|---|---|
| E1 RTOS multitasking | 2 | มี 3 task (`kaew-upload`, `kaew-mic`, `stt_upload`) ใช้ queue กับ mutex ตั้ง priority ตามความเร่งด่วน mic 3 > loop 2 > upload 1 พร้อมเหตุผลใน `firmware/include/task_priorities.h` (แก้เมื่อ 2026-12-04 build ผ่านแต่ยังไม่ได้ลองบนบอร์ดจริง) |
| E2 Interrupt-driven I/O | 2 | ขาเซ็นเซอร์ระดับน้ำที่ node ใช้ `attachInterrupt(..., CHANGE)` โดย ISR (`onLevelEdge` ใน `firmware/src/node.cpp`) บันทึกเวลาอย่างเดียว ส่วน loop ตรวจ debounce 50 ms (`firmware/include/level_edge.h`) แล้วส่ง frame ระดับน้ำทันที มีเทสต์ใน `firmware/test/level_edge_test.cpp` (host test ผ่านและ build `make node` ผ่าน แต่ยังไม่ได้ลองบนบอร์ดจริง) |
| E3 Low power | รอวัดบนบอร์ด | Sensor Node ใช้ light sleep ระหว่างรออ่านเซ็นเซอร์ ปลุกด้วย timer หรือ GPIO ระดับน้ำ และส่งเฟรม UART ให้จบก่อนพัก |
| E4 Reliable communication | 2 | ack และ retry พร้อมคิวใน Flash ที่ส่งซ้ำได้ตอนเน็ตหลุด (`sensor_queue.h`, `sensor_publisher.h`) มีเทสต์ใน `firmware/test/m3_firmware_test.cpp` |
| E5 Security | 2 | HTTPS พร้อมปักใบรับรอง CA และ Bearer token ไม่มี secret ใน repo (`gateway_wifi.h` ถูก gitignore) |
| E6 OTA update | 0 | ไม่พบ |
| E7 On-device AI | 0 | ไม่พบ |
| E8 Low-level driver / mesh | 0 | UART point-to-point แบบ M3 ไม่นับ |
| **รวม** | **≈ 8 / 10** | รอผลการวัดและทดสอบ E3 |

### วัด E3 บนบอร์ดจริง

1. ตั้ง `USE_NODE_LIGHT_SLEEP=0` ใน `firmware/platformio.ini` แล้วแฟลช Sensor Node เพื่อเก็บค่าก่อนเปิด light sleep
2. ตั้ง `USE_NODE_LIGHT_SLEEP=1` แล้วแฟลช Sensor Node อีกครั้ง วัดกระแสเฉลี่ยที่ไฟเข้าของ Node รวมเซ็นเซอร์ชุดเดิม หลังเริ่มระบบเสร็จ ใช้แรงดันและช่วงเวลาวัดเท่ากันทั้งสองรอบ
3. ตรวจว่า Gateway ยังรับค่าน้ำหนักและระดับน้ำรอบ 500 ms และค่า TDS รอบ 800 ms ได้ ลองเปลี่ยนระดับน้ำทั้งแห้งเป็นเปียกและเปียกเป็นแห้ง แล้วตรวจเวลาเฟรมแจ้งการเปลี่ยนเทียบกับ debounce 50 ms
