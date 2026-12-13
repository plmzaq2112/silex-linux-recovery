"""Compile the actual UI information readers with isolated clock/sysfs inputs."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

@unittest.skipUnless(shutil.which("gcc"), "Requires host gcc")
class InformationFallbackTests(unittest.TestCase):
    def test_invalid_clock_and_unreadable_battery_fall_back(self):
        source = (ROOT / "src/silex-ui.c").read_text()
        functions = "\n".join(re.search(r"(?ms)^static void " + name + r"\([^\n]*\) \{\n.*?^\}", source).group()
                              for name in ("format_time_str", "read_battery_str"))
        harness = r'''
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static const char *root;
static int year = 2026, available = 1;
static time_t fixture_time(time_t *value) { if (value) *value = 0; return 0; }
static struct tm *fixture_localtime(const time_t *value, struct tm *output) {
 (void)value;
 if (!available) return NULL;
 memset(output,0,sizeof(*output)); output->tm_year=year-1900;
 output->tm_hour=12; output->tm_min=34; output->tm_sec=56; return output;
}
static const char *mapped(const char *path, char *buffer, size_t size) {
 const char prefix[]="/sys/class/power_supply";
 if (!strncmp(path,prefix,sizeof(prefix)-1)) {
  int length=snprintf(buffer,size,"%s%s",root,path+sizeof(prefix)-1);
  assert(length>=0 && (size_t)length<size); return buffer;
 }
 return path;
}
static DIR *fixture_opendir(const char *path) { char buffer[4096]; return opendir(mapped(path,buffer,sizeof(buffer))); }
static FILE *fixture_fopen(const char *path,const char *mode) { char buffer[4096]; return fopen(mapped(path,buffer,sizeof(buffer)),mode); }
#define time fixture_time
#define localtime_r fixture_localtime
#define opendir fixture_opendir
#define fopen fixture_fopen
'''
        harness += functions + r'''
int main(int argc,char **argv) {
 assert(argc==2); root=argv[1]; char text[80];
 year=1970; format_time_str(text,sizeof(text)); assert(!strcmp(text,"--:--:--"));
 year=2026; available=0; format_time_str(text,sizeof(text)); assert(!strcmp(text,"--:--:--"));
 available=1; format_time_str(text,sizeof(text)); assert(!strcmp(text,"12:34:56"));
 read_battery_str(text,sizeof(text)); puts(text); return 0;
}
'''
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            code = directory / "fixture.c"; code.write_text(harness)
            executable = directory / "fixture"
            subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", str(code), "-o", str(executable)], check=True, capture_output=True)
            supplies = directory / "power"
            def read():
                return subprocess.run([str(executable), str(supplies)], capture_output=True, text=True, check=True).stdout.strip()
            self.assertEqual(read(), "BAT: N/A")
            battery = supplies / "battery"; battery.mkdir(parents=True)
            self.assertEqual(read(), "BAT: N/A")
            (battery / "capacity").write_text("")
            self.assertEqual(read(), "BAT: N/A")
            (battery / "capacity").write_text("57\n")
            self.assertEqual(read(), "BAT: 57%")
