import pytest


async def test_unknown_tasks(service_client):
    with pytest.raises(service_client.TestsuiteTaskNotFound):
        await service_client.run_task('unknown-task')


async def test_task_run(service_client, testpoint):
    @testpoint('sample-task/action')
    def task_action(data):
        pass

    # /// [run_task]
    await service_client.run_task('sample-task')
    assert task_action.times_called == 1
    # /// [run_task]


async def test_task_spawn(service_client, testpoint):
    @testpoint('sample-task/action')
    def task_action(data):
        pass

    # /// [spawn_task]
    async with service_client.spawn_task('sample-task'):
        await task_action.wait_call()
    # /// [spawn_task]


async def test_list_tasks(service_client):
    tasks = await service_client.list_tasks()
    assert 'sample-task' in tasks


@pytest.mark.parametrize('action', ['set_suspended_periodic_tasks', 'suspend_periodic_tasks'])
async def test_periodic_task_control_accepts_both_action_names(service_client, action):
    response = await service_client.post(f'/tests/{action}', json={'names': []})
    assert response.status == 200
