# ATHelpBuilder - Altirra .CHM help file preprocessor
# Copyright (C) 2026 Avery Lee
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program. If not, see <http://www.gnu.org/licenses/>.

import sys
import stat
import shutil
import re
import os
import glob
import subprocess
import argparse
from lxml import etree

class CommandLineParseError(Exception):
    pass

class BuildError(Exception):
    pass

class CachedTransform():
    def __init__(self):
        self.transform = None
        self.doc = None
        self.proc_insns = []

class Compiler():
    hhc_path: str
    chmcmd_path: str
    source_path: str
    output_path: str
    output_files: list[str] = []
    referenced_links: {str, bool} = {}
    images: {str, bool} = {}
    xslt_cache: {str, CachedTransform} = {}

    def __init__(self):
        self.xsl_insn_regex = re.compile("type=\"text/xsl\" href=\"(.*)\"")

    def run_inner(self):
        if self.hhc_path:
            if not os.path.isfile(self.hhc_path):
                raise CommandLineParseError("HTML Help Compiler not found at specified path: " + self.hhc_path)

        if self.chmcmd_path:
            if not os.path.isfile(self.chmcmd_path):
                raise CommandLineParseError("Chmcmd not found at specified path: " + self.chmcmd_path)

        if not os.path.isdir(self.source_path):
            raise BuildError("Source path does not exist: " + self.source_path)

        os.makedirs(self.output_path, exist_ok = True)

        for file in glob.glob(os.path.join(self.source_path, '*.xml')):
            if os.path.basename(file).lower() == "toc.xml":
                continue

            self.process_file(file)

        # validate links
        for path in self.output_files:
            self.referenced_links.pop(path, None)

        if len(self.referenced_links) > 0:
            for s in self.referenced_links.keys():
                print("Broken link: " + s)

            raise BuildError("One or more broken links were found.")

        self.process_toc()

        self.output_files.append("layout.css")

        with open(os.path.join(self.source_path, 'athelp.hhp'), 'r', encoding='utf-8') as f_in:
            with open(os.path.join(self.output_path, 'athelp.hhp'), 'w', encoding='utf-8') as f_out:
                for s in f_in.readlines():
                    f_out.write(s)

                f_out.write("\n[FILES]\n")

                for file in self.output_files:
                    f_out.write(file + '\n')

        css_file = os.path.join(self.source_path, 'layout.css')
        css_file_out = os.path.join(self.output_path, 'layout.css')

        if os.path.isfile(css_file_out):
            os.chmod(css_file_out, stat.S_IRUSR | stat.S_IWUSR | stat.S_IRGRP | stat.S_IROTH)

        shutil.copyfile(css_file, css_file_out)
        self.copy_images()

        self.build_help_file()

    def process_toc(self):
        transform = etree.XSLT(etree.parse(os.path.join(self.source_path, "toc.xsl"), etree.XMLParser(remove_blank_text = True)))

        parser = etree.XMLParser(remove_blank_text = True)

        doc = etree.parse(os.path.join(self.source_path, "toc.xml"), parser)
        doc.write(os.path.join(self.output_path, "toc.xml"))

        transform(doc).write_output(os.path.join(self.output_path, "athelp.hhc"))

    def process_file(self, file: str):
        filename = os.path.splitext(os.path.basename(file))[0]

        try:
            doc = etree.parse(file, etree.XMLParser(remove_blank_text = True))
        except Exception as e:
            print("Error processing {}: {}".format(file, e))
            raise

        xslname:str = None
        xsl_path:str = None
        xslt:etree.XSLT = None

        pis = []

        local_pis = iter(doc.xpath("/processing-instruction()"))

        try:
            while True:
                insn = None

                if len(pis) > 0:
                    insn = pis[0]
                    del pis[0]
                else:
                    insn = next(local_pis)

                if insn.target == "xml-stylesheet":
                    match = self.xsl_insn_regex.search(insn.text)

                    if match:
                        xslname = match.group(1)
                        xsl_path = os.path.join(os.path.dirname(file), xslname)

                        xslt_key = xsl_path.lower()

                        transform:CachedTransform = self.xslt_cache.get(xslt_key)
                        if transform is None:
                            transform = CachedTransform();

                            transform.doc = etree.parse(xsl_path, etree.XMLParser(remove_blank_text = True))
                            transform.pis = transform.doc.xpath("processing-instruction()")

                            transform.transform = etree.XSLT(transform.doc)

                            self.xslt_cache[xslt_key] = transform

                        for pi in transform.pis:
                            pis.append(pi)

                        xslt = transform.transform
                elif insn.target == "ATHelpBuilder":
                    raise BuildError("<?ATHelpBuilder?> PI is no longer supported")
                else:
                    raise BuildError("Unknown PI in " + file + ": " + insn.target)
        except StopIteration:
            pass

        if xslname is not None:
            result_filename = filename + ".html"
            result_path = os.path.join(self.output_path, result_filename)

            print(f"[xslt {xsl_path}] {file} -> {result_path}")

            # transform to XML and scan for <img> tags
            result_doc = xslt(doc)

            for src_attr in result_doc.xpath("//img[@src]/@src"):
                path = src_attr

                if not path.startswith("http:"):
                    self.images[path] = False

            for href in result_doc.xpath("//a[@href]/@href"):
                ref:str = href
                if (not ref.startswith("http:")
                    and not ref.startswith("https:")
                    and not ref.startswith("data:")
                    and not ref.startswith("javascript:")
                    and not ref.startswith("#")):
                    self.referenced_links[ref] = True

            # transform to HTML
            result_doc.write_output(result_path)

            self.output_files.append(result_filename)

    def copy_images(self):
        for s in sorted(self.images.keys()):
            s:str
            print(f"[copying image] {s}")

            rel_path_components = s.split('/')

            out_dir = os.path.join(self.output_path, *rel_path_components[:-1])
            os.makedirs(out_dir, exist_ok = True)

            out_path = os.path.join(self.output_path, *rel_path_components)
            shutil.copyfile(os.path.join(self.source_path, *rel_path_components), out_path)
            os.chmod(out_path, 0o644)

    def build_help_file(self):
        if self.chmcmd_path:
            result = subprocess.run(
                [ self.chmcmd_path, 'athelp.hhp' ],
                cwd = self.output_path
            )

            if result.returncode != 0:
                print()
                raise BuildError("HTML Help compilation failed.")
        elif self.hhc_path:
            result = subprocess.run(
                [ self.hhc_path, os.path.join(self.output_path, 'athelp.hhp') ]
            )

            if result.returncode == 0:
                print()
                raise BuildError("HTML Help compilation failed.")

    def run(self):
        print("Altirra Help Builder 2.0")
        print("Copyright (C) Avery Lee 2026. Licensed under GNU General Public License, v2 or later")
        print()

        parser = argparse.ArgumentParser(
            prog = 'ATHelpBuilder2'
        )

        parser.add_argument('source_dir', help='Source directory (containing toc.xml)')
        parser.add_argument('output_dir', help='Output directory')
        parser.add_argument('--hhc', type=str, help="Path to Microsoft HTML Help Compiler (hhc.exe) (optional)")
        parser.add_argument('--chmcmd', type=str, help="Path to Free Pascal Compiler chmcmd.exe (optional)")

        args = parser.parse_args()

        self.source_path = args.source_dir
        self.output_path = args.output_dir
        self.hhc_path = args.hhc
        self.chmcmd_path = args.chmcmd

        try:
            self.run_inner()
        except CommandLineParseError as err:
            print("Usage Error: {}".format(err))

            parser.print_help()

            sys.exit(5)
        except BuildError as err:
            print("Error: {}".format(err))
            sys.exit(10)

if __name__ == "__main__":
    Compiler().run()
