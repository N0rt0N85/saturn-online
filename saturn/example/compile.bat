@ECHO Off
REM Jo Engine's folder: set JOENGINE before running this, or change the line below
IF "%JOENGINE%"=="" SET JOENGINE=..\..\..\joengine
SET PATH=%JOENGINE%\Compiler\WINDOWS\Other Utilities;%JOENGINE%\Compiler\WINDOWS\bin;%PATH%
make re JOENGINE=%JOENGINE:\=/%
