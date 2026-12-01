# S0 Build Options — 3 подхода после двух неудач bat-скрипта

## Проблема
`build_s0.bat` из Git Bash молчит (cmd /c перехватывает вывод), редирект не работает, vcvarsall.bat непредсказуем.

## Варианты (от простого к надёжному)

### **A. PowerShell Build Script** (рекомендую)
**Идея**: заменить .bat на .ps1 — PowerShell надёжнее работает из Git Bash, явный вывод, нет vcvarsall.
```powershell
# build_s0.ps1
$env:PATH += ";X:\_Soft_For_SDF\cmake-4.5.1\cmake-4.5.1-windows-x86_64\bin"
$env:PATH += ";X:\_Soft_For_SDF\ninja-1.11.1"
# Найти vswhere, получить путь к cl.exe, добавить в PATH
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Debug
ninja -C build
```
**Плюсы**: современный, явный вывод, vswhere API вместо vcvarsall  
**Минусы**: требует vswhere (есть в VS 2017+)

---

### **B. CMake без Ninja — MSBuild**
**Идея**: `-G "Visual Studio 17 2022"` вместо Ninja → CMake вызовет MSBuild сам.
```bash
X:/_Soft_For_SDF/cmake-4.5.1/.../cmake.exe -G "Visual Studio 17 2022" -A x64 -B build
X:/_Soft_For_SDF/cmake-4.5.1/.../cmake.exe --build build --config Debug
```
**Плюсы**: не нужен vcvarsall, не нужен Ninja, CMake сам найдёт MSBuild  
**Минусы**: медленнее Ninja, сложная структура build/ (Debug/Release папки)

---

### **C. Ручная сборка через Developer Command Prompt**
**Идея**: открыть "x64 Native Tools Command Prompt for VS 2022" (ярлык в меню Пуск) → там уже настроен PATH → ручные команды cmake + ninja.
```cmd
cd M:\Neyrosety\Conept-Art-3D-Modeler
set PATH=%PATH%;X:\_Soft_For_SDF\cmake-4.5.1\...\bin;X:\_Soft_For_SDF\ninja-1.11.1
cmake -G Ninja -B build
ninja -C build
```
**Плюсы**: гарантированно работает, наглядно  
**Минусы**: ручной шаг (нельзя автоматизировать в CI), требует GUI

---

## Рекомендация
**Вариант A** (PowerShell) — современный, автоматизируемый, явный вывод. Если vswhere не найдётся → **вариант B** (MSBuild generator).

## Исключено
- ❌ Упорствовать с .bat из Git Bash — редирект не работает, вывод теряется
- ❌ Добавлять `echo` в .bat — не поможет, если vcvarsall.bat молчит/падает
