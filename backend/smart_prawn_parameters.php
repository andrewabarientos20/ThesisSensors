<?php
/**
 * Pond parameter API — POST **always inserts** a new row (append history). `update_latest` is ignored on POST.
 * PATCH updates the latest row for a pond (optional tooling). Deploy this file to the host after edits.
 *
 * Deploy: upload to `http://YOUR_HOST/smart_prawn_parameters.php`.
 * Set env vars SMARTPRAWN_DB_* or edit defaults below (copy host/user/pass/db from your old script).
 *
 * Table must allow many rows per pond_id (no UNIQUE on pond_id alone if you want history).
 * Columns used here match the common API shape: id, pond_id, temperature, pH, salinity,
 * ammonia, water_level, updated_at, pond_code.
 */

declare(strict_types=1);

header('Content-Type: application/json; charset=utf-8');
header('Access-Control-Allow-Origin: *');
header('Access-Control-Allow-Methods: GET, POST, PATCH, OPTIONS');
header('Access-Control-Allow-Headers: Content-Type');

if ($_SERVER['REQUEST_METHOD'] === 'OPTIONS') {
    http_response_code(204);
    exit;
}

$dbHost = getenv('SMARTPRAWN_DB_HOST') ?: 'localhost';
$dbName = getenv('SMARTPRAWN_DB_NAME') ?: 'smartprawn';
$dbUser = getenv('SMARTPRAWN_DB_USER') ?: 'root';
$dbPass = getenv('SMARTPRAWN_DB_PASS') ?: '';
$dbTable = getenv('SMARTPRAWN_DB_TABLE') ?: 'smart_prawn_parameters';

/** Allow only safe table identifiers (letters, digits, underscore). */
function table_ok(string $t): bool
{
    return (bool) preg_match('/^[A-Za-z][A-Za-z0-9_]{0,63}$/', $t);
}

function json_fail(string $message, int $code = 400): void
{
    http_response_code($code);
    echo json_encode(['success' => false, 'message' => $message], JSON_UNESCAPED_UNICODE);
    exit;
}

function json_ok(array $payload): void
{
    echo json_encode($payload, JSON_UNESCAPED_UNICODE);
    exit;
}

$dsn = "mysql:host={$dbHost};dbname={$dbName};charset=utf8mb4";
try {
    $pdo = new PDO($dsn, $dbUser, $dbPass, [
        PDO::ATTR_ERRMODE            => PDO::ERRMODE_EXCEPTION,
        PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
    ]);
} catch (PDOException $e) {
    json_fail('Database connection failed', 500);
}

if (!table_ok($dbTable)) {
    json_fail('Invalid SMARTPRAWN_DB_TABLE');
}

$method = $_SERVER['REQUEST_METHOD'] ?? 'GET';

if ($method === 'GET') {
    $sql = "SELECT id, pond_id, temperature, `pH` AS pH, salinity, ammonia, water_level,
                   DATE_FORMAT(updated_at, '%Y-%m-%d %H:%i:%s') AS updated_at, pond_code
            FROM `{$dbTable}`
            ORDER BY id DESC";
    $stmt = $pdo->query($sql);
    $rows = [];
    while ($row = $stmt->fetch()) {
        $pHout = $row['pH'] ?? $row['ph'] ?? '';
        $rows[] = [
            'id'          => (int) $row['id'],
            'pond_id'     => (int) $row['pond_id'],
            'temperature' => (string) $row['temperature'],
            'pH'          => (string) $pHout,
            'salinity'    => (string) $row['salinity'],
            'ammonia'     => (string) $row['ammonia'],
            'water_level' => (string) $row['water_level'],
            'updated_at'  => $row['updated_at'],
            'pond_code'   => $row['pond_code'],
        ];
    }
    json_ok(['success' => true, 'data' => $rows, 'message' => 'Data retrieved successfully']);
}

if ($method === 'POST') {
    $raw = file_get_contents('php://input');
    if ($raw === false || $raw === '') {
        json_fail('Empty body');
    }
    $data = json_decode($raw, true);
    if (!is_array($data)) {
        json_fail('Invalid JSON');
    }

    $pondId = isset($data['pond_id']) ? (int) $data['pond_id'] : 0;
    if ($pondId <= 0) {
        json_fail('pond_id required');
    }

    $pondCode = $data['pond_name'] ?? $data['pond_code'] ?? '';
    if (!is_string($pondCode)) {
        $pondCode = (string) $pondCode;
    }

    $temperature = isset($data['temperature']) ? (float) $data['temperature'] : 0.0;
    $ph          = isset($data['pH']) ? (float) $data['pH'] : 0.0;
    $salinity    = isset($data['salinity']) ? (float) $data['salinity'] : 0.0;
    $ammonia     = isset($data['ammonia']) ? (float) $data['ammonia'] : 0.0;
    $waterLevel  = isset($data['water_level']) ? (float) $data['water_level'] : 0.0;

    /** INSERT — every POST adds a new history row (`update_latest` is not used on POST). */
    $sql = "INSERT INTO `{$dbTable}`
            (pond_id, pond_code, temperature, `pH`, salinity, ammonia, water_level)
            VALUES (:pond_id, :pond_code, :temperature, :ph, :salinity, :ammonia, :water_level)";
    try {
        $stmt = $pdo->prepare($sql);
        $stmt->execute([
            ':pond_id'      => $pondId,
            ':pond_code'    => $pondCode,
            ':temperature'  => $temperature,
            ':ph'           => $ph,
            ':salinity'     => $salinity,
            ':ammonia'      => $ammonia,
            ':water_level'  => $waterLevel,
        ]);
    } catch (PDOException $e) {
        $drvCode = (int) ($e->errorInfo[1] ?? 0);
        if ($drvCode === 1062 || ($e->errorInfo[0] ?? '') === '23000') {
            json_fail(
                'Duplicate key prevented insert. Drop any UNIQUE constraint on pond_id (one row per pond) '
                    . 'so each POST adds a history row — run SHOW INDEX FROM `' . $dbTable . '`; on MySQL.',
                409
            );
        }
        json_fail('Save failed — check PHP/SQL logs. ' . $e->getMessage(), 500);
    }

    $newId = (int) $pdo->lastInsertId();

    $trackingCsv = getenv('SMARTPRAWN_TRACKING_CSV') ?: (__DIR__ . DIRECTORY_SEPARATOR . 'readings_tracking.csv');
    $readingMs = isset($data['reading_ms']) ? (string) $data['reading_ms'] : '';
    $serverTime = date('Y-m-d H:i:s');
    $fh = @fopen($trackingCsv, 'ab');
    if ($fh !== false) {
        if (flock($fh, LOCK_EX)) {
            $sz = filesize($trackingCsv);
            if ($sz === false) {
                $sz = 0;
            }
            $needHeader = $sz === 0;
            if ($needHeader) {
                fputcsv($fh, [
                    'id', 'pond_id', 'pond_code', 'server_time',
                    'reading_ms', 'temperature', 'pH', 'salinity', 'ammonia', 'water_level',
                ]);
            }
            fputcsv($fh, [
                $newId,
                $pondId,
                $pondCode,
                $serverTime,
                $readingMs,
                round($temperature, 2),
                round($ph, 2),
                round($salinity, 2),
                round($ammonia, 2),
                round($waterLevel, 2),
            ]);
            flock($fh, LOCK_UN);
        }
        fclose($fh);
    }

    json_ok([
        'success' => true,
        'message' => 'Reading saved (new row)',
        'id'      => $newId,
    ]);
}

if ($method === 'PATCH') {
    $raw = file_get_contents('php://input');
    if ($raw === false || $raw === '') {
        json_fail('Empty body');
    }
    $data = json_decode($raw, true);
    if (!is_array($data)) {
        json_fail('Invalid JSON');
    }

    $pondId = isset($data['pond_id']) ? (int) $data['pond_id'] : 0;
    if ($pondId <= 0) {
        json_fail('pond_id required');
    }

    $pondCode = $data['pond_name'] ?? $data['pond_code'] ?? '';
    if (!is_string($pondCode)) {
        $pondCode = (string) $pondCode;
    }

    $temperature = isset($data['temperature']) ? (float) $data['temperature'] : 0.0;
    $ph          = isset($data['pH']) ? (float) $data['pH'] : 0.0;
    $salinity    = isset($data['salinity']) ? (float) $data['salinity'] : 0.0;
    $ammonia     = isset($data['ammonia']) ? (float) $data['ammonia'] : 0.0;
    $waterLevel  = isset($data['water_level']) ? (float) $data['water_level'] : 0.0;

    $sel = $pdo->prepare("SELECT id FROM `{$dbTable}` WHERE pond_id = :pond_id ORDER BY id DESC LIMIT 1");
    $sel->execute([':pond_id' => $pondId]);
    $latest = $sel->fetch();
    $targetId = $latest && isset($latest['id']) ? (int) $latest['id'] : 0;

    if ($targetId > 0) {
        $sql = "UPDATE `{$dbTable}`
                SET pond_code = :pond_code, temperature = :temperature, `pH` = :ph,
                    salinity = :salinity, ammonia = :ammonia, water_level = :water_level,
                    updated_at = NOW()
                WHERE id = :id";
        try {
            $stmt = $pdo->prepare($sql);
            $stmt->execute([
                ':pond_code'    => $pondCode,
                ':temperature'  => $temperature,
                ':ph'           => $ph,
                ':salinity'     => $salinity,
                ':ammonia'      => $ammonia,
                ':water_level'  => $waterLevel,
                ':id'           => $targetId,
            ]);
        } catch (PDOException $e) {
            json_fail('Update failed — check PHP/SQL logs. ' . $e->getMessage(), 500);
        }
    } else {
        /** No row yet — same as POST (e.g. PATCH arrived before INSERT replay). */
        $sql = "INSERT INTO `{$dbTable}`
                (pond_id, pond_code, temperature, `pH`, salinity, ammonia, water_level)
                VALUES (:pond_id, :pond_code, :temperature, :ph, :salinity, :ammonia, :water_level)";
        try {
            $stmt = $pdo->prepare($sql);
            $stmt->execute([
                ':pond_id'      => $pondId,
                ':pond_code'    => $pondCode,
                ':temperature'  => $temperature,
                ':ph'           => $ph,
                ':salinity'     => $salinity,
                ':ammonia'      => $ammonia,
                ':water_level'  => $waterLevel,
            ]);
        } catch (PDOException $e) {
            json_fail('Save failed — check PHP/SQL logs. ' . $e->getMessage(), 500);
        }
        $targetId = (int) $pdo->lastInsertId();
    }

    $trackingCsv = getenv('SMARTPRAWN_TRACKING_CSV') ?: (__DIR__ . DIRECTORY_SEPARATOR . 'readings_tracking.csv');
    $readingMs = isset($data['reading_ms']) ? (string) $data['reading_ms'] : '';
    $serverTime = date('Y-m-d H:i:s');
    $fh = @fopen($trackingCsv, 'ab');
    if ($fh !== false) {
        if (flock($fh, LOCK_EX)) {
            $sz = filesize($trackingCsv);
            if ($sz === false) {
                $sz = 0;
            }
            $needHeader = $sz === 0;
            if ($needHeader) {
                fputcsv($fh, [
                    'id', 'pond_id', 'pond_code', 'server_time',
                    'reading_ms', 'temperature', 'pH', 'salinity', 'ammonia', 'water_level',
                ]);
            }
            fputcsv($fh, [
                $targetId,
                $pondId,
                $pondCode,
                $serverTime,
                $readingMs,
                round($temperature, 2),
                round($ph, 2),
                round($salinity, 2),
                round($ammonia, 2),
                round($waterLevel, 2),
            ]);
            flock($fh, LOCK_UN);
        }
        fclose($fh);
    }

    json_ok([
        'success' => true,
        'message' => ($targetId > 0 && $latest ? 'Latest row updated' : 'No prior row — inserted'),
        'id'      => $targetId,
    ]);
}

json_fail('Method not allowed', 405);
