# SPDX-License-Identifier: BSD-3-Clause
"""Identifier splitting and rendering (`tools/codegen/naming.py`)."""

from __future__ import annotations

import unittest

from tools.codegen import naming


class NamingTest(unittest.TestCase):
    def check(self, name, snake, upper, camel, pascal):
        self.assertEqual(naming.snake(name), snake, name)
        self.assertEqual(naming.upper_snake(name), upper, name)
        self.assertEqual(naming.camel(name), camel, name)
        self.assertEqual(naming.pascal(name), pascal, name)

    def test_camel_input(self):
        self.check('fileDataId', 'file_data_id', 'FILE_DATA_ID', 'fileDataId', 'FileDataId')
        self.check('mipData', 'mip_data', 'MIP_DATA', 'mipData', 'MipData')

    def test_digits(self):
        self.check('create2D', 'create_2d', 'CREATE_2D', 'create2D', 'Create2D')
        self.check('Vector3f', 'vector3f', 'VECTOR3F', 'vector3f', 'Vector3f')
        self.check('u8', 'u8', 'U8', 'u8', 'U8')
        self.check('D2rTexture', 'd2r_texture', 'D2R_TEXTURE', 'd2rTexture', 'D2rTexture')
        # A digit run stays with its word unless it starts a unit (2D):
        self.check('meshFaceIndex16Count', 'mesh_face_index16_count', 'MESH_FACE_INDEX16_COUNT',
                   'meshFaceIndex16Count', 'MeshFaceIndex16Count')
        self.check('m2Data', 'm2_data', 'M2_DATA', 'm2Data', 'M2Data')
        self.check('normalBlend1Layer', 'normal_blend1_layer', 'NORMAL_BLEND1_LAYER',
                   'normalBlend1Layer', 'NormalBlend1Layer')
        self.check('unknown3fbae7d6', 'unknown3fbae7d6', 'UNKNOWN3FBAE7D6',
                   'unknown3fbae7d6', 'Unknown3fbae7d6')
        self.check('Texture2DArray', 'texture_2d_array', 'TEXTURE_2D_ARRAY',
                   'texture2DArray', 'Texture2DArray')

    def test_acronyms(self):
        self.check('HTTPResponse', 'http_response', 'HTTP_RESPONSE', 'httpResponse', 'HTTPResponse')
        self.check('getRGBA', 'get_rgba', 'GET_RGBA', 'getRGBA', 'GetRGBA')
        self.check('RGBA8', 'rgba8', 'RGBA8', 'rgba8', 'RGBA8')
        self.assertEqual(naming.pascal('getRGBA', keep_acronyms=False), 'GetRgba')

    def test_format_and_hex_names(self):
        self.assertEqual(naming.upper_snake('R16F'), 'R16F')
        self.assertEqual(naming.upper_snake('RGBA32F'), 'RGBA32F')
        self.assertEqual(naming.upper_snake('UV1'), 'UV1')
        self.assertEqual(naming.upper_snake('Unknown0x4'), 'UNKNOWN_0X4')
        self.assertEqual(naming.upper_snake('Unk_0x1'), 'UNK_0X1')
        self.assertEqual(naming.upper_snake('UnknownFlag0x2'), 'UNKNOWN_FLAG_0X2')
        self.assertEqual(naming.upper_snake('SDOnHD'), 'SD_ON_HD')

    def test_brand_words(self):
        self.check('PKWare', 'pkware', 'PKWARE', 'pkware', 'PKWare')
        self.check('BZip2', 'bzip2', 'BZIP2', 'bzip2', 'BZip2')

    def test_snake_and_upper_input(self):
        self.check('NO_PARENT', 'no_parent', 'NO_PARENT', 'noParent', 'NoParent')
        self.check('parse_cascFs_buffer', 'parse_casc_fs_buffer', 'PARSE_CASC_FS_BUFFER',
                   'parseCascFsBuffer', 'ParseCascFsBuffer')

    def test_idempotent(self):
        for name in ('fileDataId', 'create2D', 'PKWare', 'HTTPResponse', 'NO_PARENT'):
            s = naming.snake(name)
            self.assertEqual(naming.snake(s), s)
            p = naming.pascal(name)
            self.assertEqual(naming.pascal(p), p)


if __name__ == '__main__':
    unittest.main()
