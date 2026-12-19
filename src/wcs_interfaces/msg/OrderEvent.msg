uint8 KIND_STATE_CHANGE=1     # 订单状态变化
uint8 KIND_RECORD=2           # 不改变订单状态的事件记录（拒绝、过期、重复、迟到的结果、进入等待重试、退避重发、V04、E6 等）
uint8 KIND_ALARM=3            # 报警
uint8 KIND_SYSTEM=4           # 系统通知：提出正常关闭

string run_id                 # 本次运行的运行编号
uint64 seq                    # 本次运行内从 1 起连续递增
uint8 kind
string order_id               # 与订单无关的为空
string from_state
string to_state
string trigger                # 触发源类型（I4）
string trigger_op_id          # 内核记录带有的成功推进操作号，没有为空
string reason
bool stop_triggering_batch    # 属于触发停止受理的那一次处理，只供诊断
builtin_interfaces/Time stamp # 外壳发布时的系统时间，只供人看
