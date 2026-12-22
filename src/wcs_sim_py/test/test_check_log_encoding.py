"""核对日志编码的测试（06 第 7.2、7.3 节），输出全部逐字节比对."""

import copy
import unittest

from wcs_sim_py.check_log_encoding import encode_failure, encode_record, replace_surrogates

RUN_ID = '3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b'

# 06 第 7.2 节共用编码测试的输入和输出（输出带两边的引号）。
SHARED_INPUT = bytes.fromhex('5C22080C0A0D09001F7FE4B8ADEFBFBDFF41')
SHARED_OUTPUT = bytes.fromhex(
    '225C5C5C225C625C665C6E5C725C745C75303030305C75303031667FE4B8ADEFBFBDEFBFBD4122')

# 06 第 7.2 节的 5 行示例。原始字符串中的反斜杠就是文件里的反斜杠。
EXAMPLE_1 = (
    r'{"seq":1,"mono_ns":5000000000,"run_id":null,"kind":"START","replaced":[],'
    r'"process":"station_sim","station_id":"STATION_A"}')
EXAMPLE_2 = (
    r'{"seq":2,"mono_ns":5000000100,"run_id":null,"kind":"GOAL_RECEIVED",'
    r'"replaced":["request_run_id"],"op_id":"ORD-000001-02-LOAD",'
    r'"request_run_id":"ab\t\u0001�","order_id":"ORD-000001","op_type":"LOAD",'
    r'"cargo_id":"CARGO-01","amr_id":"robot1"}')
EXAMPLE_3 = (
    r'{"seq":7,"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    r'"kind":"TRANSFER_FIRST","replaced":[],"op_id":"ORD-000001-02-LOAD",'
    r'"cargo_id":"CARGO-01","from_location":"STATION_A","to_location":"robot1",'
    r'"result":"NOT_MOVED","detail":"货物不在来源位置，实际在 \"STATION_B\"\n"}')
EXAMPLE_4 = (
    r'{"seq":12,"mono_ns":9000000500,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    r'"kind":"RAW_RESULT","replaced":[],"op_id":"ORD-000002-02-LOAD","action":"STATION",'
    r'"status":-1,"has_result":false,"code":null,"detail":null}')
EXAMPLE_5 = (
    r'{"seq":20,"mono_ns":9000000900,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
    r'"kind":"SNAPSHOT","replaced":[],"event":"StationFinished",'
    r'"event_op_id":"ORD-000001-02-LOAD","orders":[{"replaced":[],"order_id":"ORD-000001",'
    r'"state":"TO_DEST","cargo_id":"CARGO-01","cargo_location":"AMR",'
    r'"source_station":"STATION_A","dest_station":"STATION_B","amr_id":"robot1",'
    r'"active_op_id":"ORD-000001-03-NAV_DEST","active_op_type":"NAV_DEST",'
    r'"active_op_status":"ISSUED"}],"quarantined":[]}')


def to_line(text):
    """示例文字对应的文件内容."""
    return (text + '\n').encode('utf-8')


class ReplaceSurrogatesTest(unittest.TestCase):

    def test_surrogate_is_replaced(self):
        for text in ('a\ud800b', 'a\udbffb', 'a\udc00b', 'a\udfffb'):
            with self.subTest(text=ascii(text)):
                self.assertEqual(replace_surrogates(text), ('a\ufffdb', True))

    def test_other_text_is_unchanged(self):
        for text in ('', 'abc', '\ud7ff\ue000', '\ufffd', '中文', '\U0001f600'):
            with self.subTest(text=ascii(text)):
                self.assertEqual(replace_surrogates(text), (text, False))


class EncodeRecordTest(unittest.TestCase):

    def assert_fields(self, fields, replaced, encoded):
        """编码一条只有 fields 的记录，比对 replaced 和其后的字节."""
        self.assertEqual(
            encode_record(1, 2, None, 'KIND', fields),
            to_line(
                '{"seq":1,"mono_ns":2,"run_id":null,"kind":"KIND","replaced":'
                + replaced + ',' + encoded + '}'))

    def test_shared_encoding_case(self):
        text = SHARED_INPUT.decode('utf-8', 'surrogateescape')
        self.assertTrue(replace_surrogates(text)[1])
        self.assertEqual(
            encode_record(1, 2, None, 'KIND', {'text': text}),
            b'{"seq":1,"mono_ns":2,"run_id":null,"kind":"KIND","replaced":["text"],"text":'
            + SHARED_OUTPUT + b'}\n')

    def test_example_1(self):
        fields = {'process': 'station_sim', 'station_id': 'STATION_A'}
        self.assertEqual(
            encode_record(1, 5000000000, None, 'START', fields), to_line(EXAMPLE_1))

    def test_example_2(self):
        fields = {
            'op_id': 'ORD-000001-02-LOAD',
            'request_run_id': bytes.fromhex('61620901FF').decode('utf-8', 'surrogateescape'),
            'order_id': 'ORD-000001',
            'op_type': 'LOAD',
            'cargo_id': 'CARGO-01',
            'amr_id': 'robot1',
        }
        self.assertEqual(
            encode_record(2, 5000000100, None, 'GOAL_RECEIVED', fields), to_line(EXAMPLE_2))

    def test_example_3(self):
        fields = {
            'op_id': 'ORD-000001-02-LOAD',
            'cargo_id': 'CARGO-01',
            'from_location': 'STATION_A',
            'to_location': 'robot1',
            'result': 'NOT_MOVED',
            'detail': '货物不在来源位置，实际在 "STATION_B"\n',
        }
        self.assertEqual(
            encode_record(7, 9000000000, RUN_ID, 'TRANSFER_FIRST', fields), to_line(EXAMPLE_3))

    def test_example_4(self):
        fields = {
            'op_id': 'ORD-000002-02-LOAD',
            'action': 'STATION',
            'status': -1,
            'has_result': False,
            'code': None,
            'detail': None,
        }
        self.assertEqual(
            encode_record(12, 9000000500, RUN_ID, 'RAW_RESULT', fields), to_line(EXAMPLE_4))

    def test_example_5(self):
        order = {
            'order_id': 'ORD-000001',
            'state': 'TO_DEST',
            'cargo_id': 'CARGO-01',
            'cargo_location': 'AMR',
            'source_station': 'STATION_A',
            'dest_station': 'STATION_B',
            'amr_id': 'robot1',
            'active_op_id': 'ORD-000001-03-NAV_DEST',
            'active_op_type': 'NAV_DEST',
            'active_op_status': 'ISSUED',
        }
        fields = {
            'event': 'StationFinished',
            'event_op_id': 'ORD-000001-02-LOAD',
            'orders': [order],
            'quarantined': [],
        }
        self.assertEqual(
            encode_record(20, 9000000900, RUN_ID, 'SNAPSHOT', fields), to_line(EXAMPLE_5))

    def test_replaced_names_follow_field_order(self):
        self.assert_fields(
            {'b': '\ud800', 'a': 'ok', 'c': '\udfff'},
            '["b","c"]', '"b":"\ufffd","a":"ok","c":"\ufffd"')

    def test_string_array_is_named_once(self):
        self.assert_fields(
            {'names': ['\ud800', 'ok', '\ud801']},
            '["names"]', '"names":["\ufffd","ok","\ufffd"]')

    def test_string_array_is_named_when_last_item_is_clean(self):
        self.assert_fields(
            {'names': ['\ud800', 'ok']}, '["names"]', '"names":["\ufffd","ok"]')

    def test_object_array_replacement_stays_inside(self):
        self.assert_fields(
            {'cargo': [{'id': 'x', 'at': '\ud800'}, {'id': 'y', 'at': 'ok'}]},
            '[]',
            '"cargo":[{"replaced":["at"],"id":"x","at":"\ufffd"},'
            '{"replaced":[],"id":"y","at":"ok"}]')

    def test_existing_replacement_character_is_not_counted(self):
        self.assert_fields({'text': '\ufffd'}, '[]', '"text":"\ufffd"')

    def test_booleans_are_not_written_as_numbers(self):
        self.assert_fields({'yes': True, 'no': False}, '[]', '"yes":true,"no":false')

    def test_arguments_are_not_modified(self):
        fields = {'text': '\ud800', 'names': ['\ud800'], 'cargo': [{'id': '\ud800'}]}
        before = copy.deepcopy(fields)
        encode_record(1, 2, None, 'KIND', fields)
        self.assertEqual(fields, before)

    def test_unsupported_types_are_rejected(self):
        values = [
            1.5, float('nan'), b'bytes', object(), ('a',), {'id': 'x'},
            [1], ['a', {'id': 'x'}], [{'id': 1.5}]]
        for value in values:
            with self.subTest(value=repr(value)):
                with self.assertRaises(TypeError):
                    encode_record(1, 2, None, 'KIND', {'value': value})


class EncodeFailureTest(unittest.TestCase):

    def test_write_failure_with_run_id(self):
        line = encode_failure(9000000000, RUN_ID, 'write', 28, 'No space left on device', 7)
        self.assertEqual(line, to_line(
            '{"mono_ns":9000000000,"run_id":"3f9c0a1e7b2d4c6f8a0b1c2d3e4f5a6b",'
            '"kind":"LOG_FAILURE","call":"write","errno":28,"error":"No space left on device",'
            '"failed_seq":7,"verify_list":null}'))
        self.assertNotIn(b'"seq"', line)
        self.assertNotIn(b'replaced', line)

    def test_flush_failure_before_binding(self):
        line = encode_failure(5000000000, None, 'fsync', 5, 'Input/output error', None)
        self.assertEqual(line, to_line(
            '{"mono_ns":5000000000,"run_id":null,"kind":"LOG_FAILURE","call":"fsync",'
            '"errno":5,"error":"Input/output error","failed_seq":null,"verify_list":null}'))
        self.assertNotIn(b'"seq"', line)
        self.assertNotIn(b'replaced', line)

    def test_error_text_with_surrogate_can_be_encoded(self):
        self.assertEqual(encode_failure(1, None, 'close', 5, 'x\udcff', None), to_line(
            '{"mono_ns":1,"run_id":null,"kind":"LOG_FAILURE","call":"close",'
            '"errno":5,"error":"x\ufffd","failed_seq":null,"verify_list":null}'))


if __name__ == '__main__':
    unittest.main()
