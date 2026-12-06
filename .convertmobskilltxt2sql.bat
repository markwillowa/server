@echo off
echo Navigating to tools folder...

:: Change directory to the tools folder
cd tools

echo Starting rAthena SQL conversion...

:: Conversion 1: Pre-RE Mob Skill DB
perl convert_sql.pl --i=../db/pre-re/mob_skill_db.txt --o=../sql-files/mob_skill_db.sql --t=pre --m=mob_skill --table=mob_skill_db
if %errorlevel% equ 0 (echo Task 1: Success) else (echo Task 1: Failed)

echo.

:: Conversion 2: Import Mob Skill DB
perl convert_sql.pl --i=../db/import/mob_skill_db.txt --o=../sql-files/mob_skill_db2.sql --t=pre --m=mob_skill --table=mob_skill_db2
if %errorlevel% equ 0 (echo Task 2: Success) else (echo Task 2: Failed)

echo.
echo Conversion process finished.
pause