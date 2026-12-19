uint8 READY=1
uint8 BUSY=2
uint8 ERROR=3
uint8 OFFLINE=4

string device_id              # AMR 和工作站的编号全局唯一，事件只带编号，不带设备类型
string protocol               # nav2 / vda5050 / ros2_action / modbus_tcp
uint8 state
bool online                   # 内核标志原样给出，“离线且就绪”的组合也能看出
bool ready
string current_op_id
string[] unavailable_fields   # 见“字段不可用的表示”
