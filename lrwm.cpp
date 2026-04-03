#include <iostream>
#include <fstream>
#include <sstream>
#include <dirent.h>
#include <unistd.h>
#include <cstring>
#include <vector>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <linux/ioprio.h>
#include <sched.h>

using namespace std;

enum Mode {IDLE, ACTIVE, GAMING, CRITICAL};
Mode currentMode = IDLE;


// PROCESS DETECTOR
bool is_realtime_candidate(int pid)
{
    string base = "/proc/" + to_string(pid) + "/";

    // 1) CPU usage heuristic
    ifstream stat(base + "stat");
    long utime, stime;
    string tmp;
    for(int i=0;i<13;i++) stat >> tmp;
    stat >> utime >> stime;

    long cpu_time = utime + stime;
    if(cpu_time < 2000) return false;

    // 2) Thread count heuristic
    ifstream status(base + "status");
    string line;
    int threads = 0;

    while(getline(status,line))
        if(line.find("Threads:") != string::npos)
            threads = stoi(line.substr(9));

    if(threads < 5) return false;

    // 3) Memory usage heuristic
    ifstream statm(base + "statm");
    long pages;
    statm >> pages;
    long memMB = pages * 4 / 1024;
    if(memMB < 500) return false;

    return true;
}

int find_realtime_pid()
{
    DIR* dir = opendir("/proc");
    struct dirent* entry;

    while ((entry = readdir(dir)) != NULL)
    {
        if (!isdigit(entry->d_name[0])) continue;
        int pid = stoi(entry->d_name);

        if (is_realtime_candidate(pid))
        {
            closedir(dir);
            return pid;
        }
    }

    closedir(dir);
    return -1;
}


// PSI READERS
double read_pressure_avg10(const string &path)
{
    ifstream file(path);
    string line;

    while (getline(file, line))
    {
        if (line.find("some") != string::npos)
        {
            size_t pos = line.find("avg10=");
            if (pos != string::npos)
            {
                string val = line.substr(pos + 6);
                return stod(val);
            }
        }
    }
    return 0.0;
}

// DECISION ENGINE

Mode decide_mode(double risk)
{
    if (risk > 6) return CRITICAL;
    if (risk > 3) return GAMING;
    if (risk > 1.5) return ACTIVE;
    return IDLE;
}

string mode_name(Mode m)
{
    if(m==IDLE) return "IDLE";
    if(m==ACTIVE) return "ACTIVE";
    if(m==GAMING) return "GAMING";
    return "CRITICAL";
}

// ACTUATORS

void set_governor(string gov)
{
    system(("echo " + gov +
      " | tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor > /dev/null").c_str());
}

void boost_cpu(int pid)
{
    setpriority(PRIO_PROCESS, pid, -15);

    sched_param param;
    param.sched_priority = 20;
    sched_setscheduler(pid, SCHED_RR, &param);
}

void boost_io(int pid)
{
    syscall(SYS_ioprio_set, 1, pid,
        IOPRIO_PRIO_VALUE(IOPRIO_CLASS_RT, 0));
}

void drop_cache()
{
    system("sync");
    system("echo 1 > /proc/sys/vm/drop_caches");
}

void enable_game_memory_mode()
{
    system("sysctl vm.swappiness=10");
    system("sysctl vm.vfs_cache_pressure=50");
    system("sysctl vm.dirty_ratio=8");
}

void disable_game_memory_mode()
{
    system("sysctl vm.swappiness=60");
    system("sysctl vm.vfs_cache_pressure=100");
    system("sysctl vm.dirty_ratio=20");
}

// MAIN LOOP
int main()
{
    cout << "LRWM started\n";

    while(true)
    {
        int pid = find_realtime_pid();

        double cpu = read_pressure_avg10("/proc/pressure/cpu");
        double io  = read_pressure_avg10("/proc/pressure/io");
        double mem = read_pressure_avg10("/proc/pressure/memory");

        double risk = cpu*0.6 + io*0.3 + mem*0.1;
        Mode newMode = decide_mode(risk);

        cout << "CPU:" << cpu << " IO:" << io << " MEM:" << mem
             << " Risk:" << risk << " Mode:" << mode_name(newMode) << endl;

        if(newMode != currentMode)
        {
            cout << "Switching mode -> " << mode_name(newMode) << endl;

            if(newMode == IDLE)
            {
                set_governor("schedutil");
                disable_game_memory_mode();
            }

            if(newMode == ACTIVE)
            {
                set_governor("performance");
            }

            if(newMode == GAMING && pid != -1)
            {
                boost_cpu(pid);
                boost_io(pid);
                enable_game_memory_mode();
            }

            if(newMode == CRITICAL && pid != -1)
            {
                boost_cpu(pid);
                boost_io(pid);
                drop_cache();
                enable_game_memory_mode();
            }

            currentMode = newMode;
        }

        usleep(200000);
    }
}