string run_id                 # 本次运行的运行编号（04 第 1.1、4.7 节）
bool stopped                  # 是否已停止受理（04 第 4.6 节），进程结束前不会变回 false
bool shutting_down            # 是否已提出正常关闭请求（04 第 4.7 节）
string stop_reason            # 停止受理的首个原因，未停止为空
string stop_trigger           # 触发停止的输入、所处步骤和能核实的订单号、操作号，未停止为空
uint64 stop_event_seq         # 停止受理报警在 OrderEvent 中的 seq；0 表示未分配，不能据此判断是否停止
