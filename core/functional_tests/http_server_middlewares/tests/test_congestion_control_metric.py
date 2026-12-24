async def test_congestion_control_rejected_429(service_client):
    metric = 'congestion-control.rps.rejected-429'

    async def get_metric():
        response = await service_client.get('/service/monitor', params={'format': 'pretty', 'path': metric})
        assert response.status_code == 200
        return int(response.text.strip().split('\t')[-1])

    try:
        response = await service_client.post('/set-limit', params={'enabled': 'true'})
        assert response.status_code == 200

        assert (await service_client.get('/combined')).status_code == 429
        before = await get_metric()

        assert (await service_client.get('/server-only')).status_code == 429
        assert (await service_client.get('/combined')).status_code == 429
        assert await get_metric() == before + 2

        # Requests to the unthrottled control and monitoring handlers are not counted.
        assert await get_metric() == before + 2
    finally:
        await service_client.post('/set-limit', params={'enabled': 'false'})
